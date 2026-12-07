
#include "satrar/rar/RarVerifier.hpp"
#include "satrar/rar/Rewriter.hpp"

#include <algorithm>
#include <utility>

namespace satrar::rar {

const char* rarAcceptanceName(RarAcceptance acceptance) noexcept {
    switch (acceptance) {
        case RarAcceptance::Accepted: return "accepted";
        case RarAcceptance::Rejected: return "rejected";
        case RarAcceptance::Unverified: return "indeterminate";
    }
    return "indeterminate";
}

const char* rarStageName(RarStage stage) noexcept {
    switch (stage) {
        case RarStage::None: return "none";
        case RarStage::Addition: return "addition";
        case RarStage::Removal: return "removal";
    }
    return "none";
}

namespace {

EquivalenceResult failure(EquivalenceVerdict verdict, const std::string& message) {
    EquivalenceResult result;
    result.verdict = verdict;
    result.message = message;
    return result;
}

}  // namespace

void decideStage(RarVerificationResult& result, RarStage stage, const EquivalenceResult& stageResult) {
    result.failedStage = stage;
    result.acceptance = stageResult.verdict == EquivalenceVerdict::NotEquivalent ? RarAcceptance::Rejected
                                                                                  : RarAcceptance::Unverified;
    result.message = std::string(rarStageName(stage)) + ": " + stageResult.message;
}

std::vector<RarVerificationResult> verifyChunk(const aig::Circuit& golden,
                                               const std::vector<Alternative>& alternatives,
                                               std::optional<std::uint32_t> timeout) {
    std::vector<RarVerificationResult> results(alternatives.size());
    std::vector<std::optional<aig::Circuit>> added(alternatives.size());
    std::vector<CircuitPair> additionPairs;
    std::vector<std::size_t> additionIndex;
    for (std::size_t index = 0; index < alternatives.size(); ++index) {
        try {
            added[index] = Rewriter::addAlternative(golden, alternatives[index]);
        } catch (const std::exception& ex) {
            results[index].addition = failure(EquivalenceVerdict::InvalidInput, ex.what());
            decideStage(results[index], RarStage::Addition, results[index].addition);
            continue;
        }
        additionPairs.push_back({&golden, &*added[index]});
        additionIndex.push_back(index);
    }
    const EquivalenceChecker checker;
    const auto addition = checker.checkAll(additionPairs, timeout);
    for (std::size_t job = 0; job < additionIndex.size(); ++job) {
        const auto index = additionIndex[job];
        results[index].addition = addition[job];
        if (addition[job].verdict != EquivalenceVerdict::Equivalent) {
            decideStage(results[index], RarStage::Addition, addition[job]);
        }
    }

    std::vector<std::optional<aig::Circuit>> removed(alternatives.size());
    std::vector<CircuitPair> removalPairs;
    std::vector<std::size_t> removalIndex;
    for (const auto index : additionIndex) {
        if (results[index].addition.verdict != EquivalenceVerdict::Equivalent) continue;
        try {
            const auto target =
                std::visit([](const auto& item) { return item.attachment.target; }, alternatives[index]);
            removed[index] = Rewriter::removeTarget(*added[index], target);
        } catch (const std::exception& ex) {
            results[index].removal = failure(EquivalenceVerdict::InvalidInput, ex.what());
            decideStage(results[index], RarStage::Removal, *results[index].removal);
            continue;
        }
        removalPairs.push_back({&*added[index], &*removed[index]});
        removalIndex.push_back(index);
    }
    const auto removal = checker.checkAll(removalPairs, timeout);
    for (std::size_t job = 0; job < removalIndex.size(); ++job) {
        const auto index = removalIndex[job];
        results[index].removal = removal[job];
        if (removal[job].verdict != EquivalenceVerdict::Equivalent) {
            decideStage(results[index], RarStage::Removal, removal[job]);
            continue;
        }
        results[index].acceptance = RarAcceptance::Accepted;
        results[index].failedStage = RarStage::None;
        results[index].rewritten = std::move(removed[index]);
        results[index].message = removal[job].message;
    }
    for (auto& result : results) {
        result.verifySeconds = result.addition.elapsedSeconds;
        if (result.removal) result.verifySeconds += result.removal->elapsedSeconds;
    }
    return results;
}

RarVerificationResult RarVerifier::verify(const aig::Circuit& golden, const Alternative& alt,
                                           std::optional<std::uint32_t> timeout) const {
    auto batch = verifyAll(golden, {alt}, timeout);
    if (batch.empty()) return {};
    return std::move(batch.front());
}

std::vector<RarVerificationResult> RarVerifier::verifyAll(const aig::Circuit& golden,
                                                          const std::vector<Alternative>& alternatives,
                                                          std::optional<std::uint32_t> timeout) const {
    std::vector<RarVerificationResult> results;
    results.reserve(alternatives.size());
    constexpr std::size_t batchSize = 64;
    for (std::size_t begin = 0; begin < alternatives.size(); begin += batchSize) {
        const auto end = std::min(begin + batchSize, alternatives.size());
        auto chunk = verifyChunk(golden, {alternatives.begin() + static_cast<std::ptrdiff_t>(begin),
                                           alternatives.begin() + static_cast<std::ptrdiff_t>(end)},
                                  timeout);
        results.insert(results.end(), std::make_move_iterator(chunk.begin()), std::make_move_iterator(chunk.end()));
    }
    return results;
}

}  // namespace satrar::rar
