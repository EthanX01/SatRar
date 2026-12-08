#include "satrar/rar/Optimizer.hpp"

#include "satrar/aig/BenchParser.hpp"
#include "satrar/aig/BenchWriter.hpp"
#include "satrar/rar/EquivalenceChecker.hpp"
#include "satrar/rar/NativeRewrite.hpp"
#include "satrar/rar/SatRarEngine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace satrar::rar {
namespace {

using Clock = std::chrono::steady_clock;
using PinKey = std::uint64_t;

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

Clock::duration seconds(double value) {
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(value));
}

PinKey pinKey(std::uint32_t var, std::uint8_t pin) {
    return (static_cast<PinKey>(var) << 8) | pin;
}

struct Revision {
    analysis::FaultContext context;
    NativeRewriteIndex index;
    SatRarEngine engine;
    mutable std::string aigerBytes;

    Revision(aig::Circuit circuit, bool cacheDominatorProjections, std::string precomputedAiger = {})
        : context(std::move(circuit), cacheDominatorProjections), index(context.circuit()), engine(context),
          aigerBytes(std::move(precomputedAiger)) {}
    [[nodiscard]] const aig::Circuit& circuit() const { return context.circuit(); }
    [[nodiscard]] const std::string& cachedAiger(double& writeSeconds) const {
        if (aigerBytes.empty()) {
            const auto start = Clock::now();
            aigerBytes = EquivalenceChecker::serializeBinaryAiger(context.circuit());
            writeSeconds += elapsed(start);
        }
        return aigerBytes;
    }
    void setCachedAiger(std::string bytes) const {
        if (!bytes.empty()) aigerBytes = std::move(bytes);
    }
};

/// Persistent structural and exploration queues. Priorities are updated only near a rewrite.
class PinQueue {
public:
    PinQueue(const Revision& revision, std::uint32_t seed) {
        std::vector<PinKey> keys;
        const auto& nodes = revision.circuit().nodes();
        for (aig::NodeId id = 0; id < nodes.size(); ++id) {
            if (!nodes[id].isLogic() || !revision.index.live(id)) continue;
            const auto inputs = nodes[id].inputLiterals();
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const auto key = pinKey(nodes[id].aagVar, static_cast<std::uint8_t>(i));
                offer(revision, key, 1);
                if (assigned_.count(key) != 0) keys.push_back(key);
            }
        }
        std::mt19937 random(seed);
        std::shuffle(keys.begin(), keys.end(), random);
        exploration_.assign(keys.begin(), keys.end());
    }

    [[nodiscard]] std::vector<PinKey> take(std::size_t count) {
        std::vector<PinKey> result;
        const auto rankedCount = std::max<std::size_t>(1, count * 7 / 10);
        for (std::size_t i = 0; i < rankedCount && i < count && !ranked_.empty(); ++i) {
            takePin(ranked_.begin()->key, result);
        }
        while (result.size() < count && !exploration_.empty()) {
            const auto key = exploration_.front();
            exploration_.pop_front();
            if (assigned_.count(key) != 0) takePin(key, result);
        }
        while (result.size() < count && !ranked_.empty()) takePin(ranked_.begin()->key, result);
        return result;
    }

    void refresh(const Revision& previous, const Revision& next, const std::vector<std::uint32_t>& touched) {
        const auto& before = previous.circuit();
        const auto& after = next.circuit();
        std::unordered_set<std::uint32_t> receivers(touched.begin(), touched.end());
        for (const auto var : touched) {
            for (const auto* circuit : {&before, &after}) {
                const auto id = circuit->findNodeByAigVar(var);
                if (id == aig::kInvalidNodeId) continue;
                for (const auto wire : circuit->fanoutWires(id)) {
                    receivers.insert(circuit->nodes()[wire.destination].aagVar);
                }
            }
        }
        std::vector<std::uint32_t> ordered(receivers.begin(), receivers.end());
        std::sort(ordered.begin(), ordered.end());
        for (const auto var : ordered) {
            const auto oldId = before.findNodeByAigVar(var);
            if (oldId != aig::kInvalidNodeId && before.nodes()[oldId].isLogic()) {
                const auto pins = before.nodes()[oldId].inputLiterals().size();
                for (std::size_t pin = 0; pin < pins; ++pin) erase(pinKey(var, static_cast<std::uint8_t>(pin)));
            }
            const auto id = after.findNodeByAigVar(var);
            if (id == aig::kInvalidNodeId || !after.nodes()[id].isLogic() || !next.index.live(id)) continue;
            const auto pins = after.nodes()[id].inputLiterals().size();
            for (std::size_t pin = 0; pin < pins; ++pin) {
                const auto key = pinKey(var, static_cast<std::uint8_t>(pin));
                offer(next, key, 0);
            }
        }
    }

    void retry(const Revision& revision, PinKey key) {
        offer(revision, key, 1);
        if (assigned_.count(key) != 0) exploration_.push_back(key);
    }

    [[nodiscard]] std::vector<PinKey> sample(std::size_t count) const {
        std::vector<PinKey> result;
        for (const auto key : exploration_) {
            if (result.size() == count) break;
            if (assigned_.count(key) != 0) result.push_back(key);
        }
        for (const auto& pin : ranked_) {
            if (result.size() == count) break;
            result.push_back(pin.key);
        }
        return result;
    }

private:
    struct Priority {
        int dirty;
        int refs;
        PinKey key;

        bool operator<(const Priority& other) const {
            if (dirty != other.dirty) return dirty < other.dirty;
            if (refs != other.refs) return refs < other.refs;
            return key < other.key;
        }
    };

    void offer(const Revision& revision, PinKey key, int dirty) {
        const auto& circuit = revision.circuit();
        const auto receiver = circuit.findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
        if (receiver == aig::kInvalidNodeId || !circuit.nodes()[receiver].isLogic() || !revision.index.live(receiver)) return;
        const auto inputs = circuit.nodes()[receiver].inputLiterals();
        const auto pin = static_cast<std::uint8_t>(key);
        if (pin >= inputs.size() || inputs[pin].isConstant()) return;
        const auto driver = circuit.findNodeByAigVar(inputs[pin].variable());
        const auto refs = circuit.nodes()[driver].isLogic() ? revision.index.references(driver) : 100000;
        const Priority priority{dirty, refs, key};
        if (assigned_.emplace(key, priority).second) ranked_.insert(priority);
    }

    void erase(PinKey key) {
        const auto found = assigned_.find(key);
        if (found == assigned_.end()) return;
        ranked_.erase(found->second);
        assigned_.erase(found);
    }

    void takePin(PinKey key, std::vector<PinKey>& result) {
        result.push_back(key);
        erase(key);
    }

    std::set<Priority> ranked_;
    std::unordered_map<PinKey, Priority> assigned_;
    std::deque<PinKey> exploration_;
};

struct Move {
    Alternative alternative;
    int gain;
    std::string key;
    std::size_t newlySingleUse;
    int unlockedMffc;
    std::size_t addedGates;
    bool directRemoval;
    const char* stage;
};

const Attachment& attachment(const Alternative& alternative) {
    return std::visit([](const auto& candidate) -> const Attachment& { return candidate.attachment; }, alternative);
}

const char* alternativeKind(const Alternative& alternative) {
    return std::holds_alternative<WireAlternative>(alternative) ? "wire" : "gate";
}

bool keepAlternative(const Alternative& alternative, OptimizeOptions::Alternatives kind) {
    return kind == OptimizeOptions::Alternatives::Both ||
           (kind == OptimizeOptions::Alternatives::Wire) == std::holds_alternative<WireAlternative>(alternative);
}

SatRarOptions searchOptions(const OptimizeOptions& options, Clock::time_point deadline) {
    SatRarOptions search;
    search.mode = options.alternatives == OptimizeOptions::Alternatives::Wire ? SatRarMode::SrarWire
                                                                              : SatRarMode::SrarGate;
    search.includeDominatorSa1 = options.dualDominatorPolarity;
    search.maxTrials = options.maxTrials;
    search.cancelled = [deadline] { return Clock::now() >= deadline; };
    return search;
}

std::string sources(const Revision& revision, const Alternative& alternative) {
    std::string names;
    const auto append = [&](aig::Literal edge) {
        if (!names.empty()) names += ',';
        if (edge.isConstant()) {
            names += edge.valueIfConstant() ? "1" : "0";
            return;
        }
        if (edge.inverted()) names += '~';
        names += revision.index.name(revision.circuit().findNodeByAigVar(edge.variable()));
    };
    std::visit([&](const auto& candidate) {
        if constexpr (std::is_same_v<std::decay_t<decltype(candidate)>, WireAlternative>) {
            append(candidate.source);
        } else {
            for (const auto operand : candidate.conjunction) append(operand);
            for (const auto operand : candidate.disjunction) append(operand);
        }
    }, alternative);
    return names;
}

std::string join(const std::vector<std::string>& values) {
    std::string result;
    for (const auto& value : values) {
        if (!result.empty()) result += ',';
        result += value;
    }
    return result;
}

struct Metrics {
    struct Outcome {
        std::size_t attempts = 0;
        std::size_t wins = 0;
        double gain = 0;
        double seconds = 0;
    };
    struct Tier {
        std::array<Outcome, 4> outcomes;
        std::size_t opportunities = 0;
        std::size_t promoted = 0;
        std::size_t improved = 0;
        double querySeconds = 0;
        double deepSeconds = 0;
    };
    std::array<Tier, 2> tiers;
    std::ostream* tierLog = nullptr;
    std::ostream* lookaheadLog = nullptr;
    std::size_t queries = 0;
    std::size_t wire = 0;
    std::size_t gate = 0;
    double search = 0;
    double preview = 0;
    double lookahead = 0;
    double revisionRebuild = 0;
    std::size_t revisionRebuilds = 0;
    double cec = 0;
    double moveCec = 0;
    double checkpointCec = 0;
    double aigerWrite = 0;
    double abcRun = 0;
    double serialize = 0;
    double checkpoint = 0;
    double scheduling = 0;
    double projection = 0;
    std::size_t projectionBuilds = 0;
    std::size_t projectionCacheHits = 0;
    std::size_t singleAffectedNary = 0;
    std::size_t singleAffectedUnary = 0;
    std::size_t multiAffectedGates = 0;
    std::size_t multiAffectedXor = 0;
    std::size_t projectionSkipped = 0;
    double setup = 0;
    double shallow = 0;
    std::size_t shallowTrials = 0;
    std::size_t deepTrials = 0;
    std::size_t deepRoots = 0;
    std::size_t shallowCutoffs = 0;
    std::size_t zeroGainReserved = 0;
    std::size_t zeroGainCommitted = 0;
    std::size_t zeroGainPositivePaths = 0;
    std::size_t negGainExplored = 0;
    std::size_t negGainCommitted = 0;
    std::size_t negGainPositivePaths = 0;
    std::size_t directRedundancyFound = 0;
    std::size_t directRedundancyCommitted = 0;
    std::size_t zeroWrapperCommitted = 0;
    std::size_t sa1Committed = 0;
    std::size_t backtracks = 0;
    std::size_t backtrackWins = 0;
    std::size_t postBacktrackImprovements = 0;
    std::size_t checkpointRollbacks = 0;
    struct NegBucket {
        std::size_t attempts = 0;
        std::size_t wins = 0;
        double netGain = 0;
    };
    std::array<NegBucket, 4> negBuckets;
    std::size_t lookaheadChildren = 0;
    std::size_t lookaheadTruncated = 0;
};

struct SearchResult {
    std::vector<Move> moves;
    std::size_t consumed = 0;
};

int releaseHint(const Revision& revision, aig::Literal driver) {
    const auto& circuit = revision.circuit();
    std::vector<aig::Literal> pending{driver};
    std::unordered_set<aig::NodeId> seen;
    while (!pending.empty() && seen.size() < 6) {
        const auto edge = pending.back();
        pending.pop_back();
        if (edge.isConstant()) continue;
        const auto id = circuit.findNodeByAigVar(edge.variable());
        if (circuit.nodes()[id].isLogic() && revision.index.references(id) == 1 && seen.insert(id).second) {
            for (const auto input : circuit.nodes()[id].inputLiterals()) pending.push_back(input);
        }
    }
    return static_cast<int>(seen.size());
}

SearchResult searchPins(Revision& revision, const std::vector<PinKey>& pins, const OptimizeOptions& options,
                        Clock::time_point deadline, std::size_t round, int hop,
                        const std::string& parentKey, Metrics& metrics, std::ostream* candidates,
                        bool allowLateDeep = false, bool fullDualPolarity = false) {
    SearchResult result;
    const bool tiered = options.gateSearch != OptimizeOptions::GateSearch::Full &&
                        options.alternatives != OptimizeOptions::Alternatives::Wire;
    const bool shallowOnly = tiered && options.gateSearch == OptimizeOptions::GateSearch::ShallowOnly;
    const bool rankAlternatives = tiered || options.rankAlternatives;
    const bool scoreZeroGain = hop == 1 && options.policy == OptimizeOptions::Policy::Lookahead2 &&
                               options.reserveZeroGainLookahead;
    const bool scoreNegative = hop == 1 && options.policy == OptimizeOptions::Policy::Lookahead2 &&
                               options.negativeLookaheadFloor < 0;
    auto& tier = metrics.tiers.at(static_cast<std::size_t>(hop - 1));
    int bestInBatch = 0;
    for (const auto key : pins) {
        if (Clock::now() >= deadline) break;
        ++result.consumed;
        const auto id = revision.circuit().findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
        const auto pin = static_cast<std::uint8_t>(key);
        if (id == aig::kInvalidNodeId || !revision.circuit().nodes()[id].isLogic() || !revision.index.live(id)) continue;
        const auto inputs = revision.circuit().nodes()[id].inputLiterals();
        if (pin >= inputs.size() || inputs[pin].isConstant()) continue;
        const auto hint = (tiered || allowLateDeep) ? releaseHint(revision, inputs[pin]) : 0;
        for (const auto stuck : {analysis::StuckAt::Zero, analysis::StuckAt::One}) {
            if (Clock::now() >= deadline) break;
            const auto queryDeadline = std::min(deadline, Clock::now() + seconds(0.35));
            const analysis::PinFault fault{{id, pin}, stuck};
            struct Preview {
                int gain;
                std::string removed;
                std::size_t newlySingleUse;
                int unlockedMffc;
                std::size_t addedGates;
            };
            std::unordered_map<std::string, Preview> cachedPreviews;
            const auto preview = [&](const Alternative& alternative, const std::string& keyText) -> const Preview& {
                const auto cached = cachedPreviews.find(keyText);
                if (cached != cachedPreviews.end()) return cached->second;
                const auto began = Clock::now();
                NativeRewrite patch(revision.index);
                patch.add(alternative, options.absorbDominator);
                patch.remove(fault);
                const auto gain = revision.index.gateCount() - patch.gateCount();
                const auto addedGates = patch.addedGateCount();
                const bool wantSingleUse =
                    (scoreZeroGain && gain == 0) ||
                    (scoreNegative && gain < 0 && gain >= options.negativeLookaheadFloor) ||
                    (options.structuralTieBreak && gain > 0);
                const auto newlySingleUse = wantSingleUse ? patch.newlySingleUseGates() : 0;
                const auto unlockedMffc =
                    ((scoreNegative && gain < 0 && gain >= options.negativeLookaheadFloor) ||
                     (options.structuralTieBreak && gain >= 0))
                        ? patch.maxUnlockedMffc()
                        : 0;
                auto inserted = cachedPreviews.emplace(
                    keyText, Preview{gain, join(patch.removedGates()), newlySingleUse, unlockedMffc, addedGates});
                metrics.preview += elapsed(began);
                return inserted.first->second;
            };
            auto search = searchOptions(options, queryDeadline);
            const bool useFullDual = fullDualPolarity || (options.dualDominatorPolarity && hint >= 3);
            if (options.dualDominatorPolarity && !useFullDual) {
                search.preferNativeDominatorPolarity = true;
            }
            const auto start = Clock::now();
            const auto priorPreview = metrics.preview;
            const auto opportunitiesBefore = tier.opportunities;
            revision.engine.setPinTarget(fault);
            auto found = [&]() -> std::vector<Alternative> {
                if (tiered) search.tieredGateSearch.emplace();
                if (!tiered || shallowOnly) {
                    revision.engine.setOptions(std::move(search));
                    return revision.engine.run();
                }
                const auto outcome = [&](const GateSearchOpportunity& item) -> Metrics::Outcome& {
                    return tier.outcomes[std::size_t(item.signaledRoots != 0) * 2 + std::size_t(hint >= 2)];
                };
                const auto rateFor = [&](const GateSearchOpportunity& item) {
                    const auto& bucket = outcome(item);
                    const double probability = (static_cast<double>(bucket.wins) + 0.5) /
                                               (static_cast<double>(bucket.attempts) + 2.0);
                    const double meanGain = (bucket.gain + 1.0) / (static_cast<double>(bucket.wins) + 1.0);
                    const double meanSeconds = (bucket.seconds + 0.008) /
                                               (static_cast<double>(bucket.attempts) + 1.0);
                    return probability * meanGain / std::max(0.001, meanSeconds);
                };
                const auto writeTier = [&](const GateSearchOpportunity& item, double rate, std::size_t roots,
                                           int marginalGain, double cost, const char* result) {
                    if (!metrics.tierLog) return;
                    *metrics.tierLog << round << '\t' << hop << '\t' << parentKey << '\t'
                                     << revision.index.name(id) << '\t' << int(pin) << "\tsa" << int(stuck) << '\t'
                                     << revision.index.name(item.attachment) << '\t' << hint << '\t' << item.roots
                                     << '\t' << item.signaledRoots << '\t' << item.shallowGain << '\t'
                                     << bestInBatch << '\t' << rate << '\t' << roots << '\t' << marginalGain << '\t'
                                     << cost << '\t' << result << '\n';
                };
                std::size_t requestedRoots = 0;
                double decisionRate = 0;
                auto& stages = *search.tieredGateSearch;
                stages.gain = [&](const Alternative& alternative) {
                    if (!keepAlternative(alternative, options.alternatives)) return 0;
                    return preview(alternative, canonicalKey(revision.circuit(), alternative)).gain;
                };
                stages.promote = [&](const GateSearchOpportunity& item) {
                    ++tier.opportunities;
                    decisionRate = rateFor(item);
                    const bool explore = outcome(item).attempts < 2 ||
                                         (tier.opportunities + options.seed) % 10 == 0;
                    const double availableShare = 0.25 * (tier.querySeconds + elapsed(start)) + 0.004;
                    const bool behind = item.shallowGain + std::max(1, hint) < bestInBatch;
                    const bool budget = tier.deepSeconds < availableShare;
                    const bool promising = decisionRate >= (behind ? 24.0 : 12.0);
                    if (!budget || (!explore && !promising)) {
                        writeTier(item, decisionRate, 0, 0, 0, budget ? "SkipRate" : "SkipBudget");
                        return std::size_t{0};
                    }
                    requestedRoots = std::min(item.roots, decisionRate >= 30.0 && item.signaledRoots != 0
                                                             ? std::size_t{2} : std::size_t{1});
                    return requestedRoots;
                };
                stages.observe = [&](const GateSearchOpportunity& item, int gain, double cost, bool cutoff) {
                    const int marginal = std::max(0, item.shallowGain + gain - std::max(item.shallowGain, bestInBatch));
                    auto& bucket = outcome(item);
                    ++bucket.attempts;
                    bucket.wins += marginal > 0;
                    bucket.gain += marginal;
                    bucket.seconds += cost;
                    ++tier.promoted;
                    tier.improved += marginal > 0;
                    tier.deepSeconds += cost;
                    writeTier(item, decisionRate, requestedRoots, marginal, cost, cutoff ? "Capped" : "Probed");
                };
                // These callbacks borrow query-local state, so the engine consumes them synchronously.
                revision.engine.setOptions(std::move(search));
                auto alternatives = revision.engine.run();
                revision.engine.setOptions({});
                return alternatives;
            }();
            auto stats = revision.engine.statistics();
            auto accumulateFaultProfile = [&](const SatRarStatistics& s) {
                metrics.projection += s.profileProjection;
                metrics.setup += s.profileSetup;
                const auto& fp = revision.context.profile();
                metrics.projectionBuilds += fp.projections;
                metrics.projectionCacheHits += fp.projectionCacheHits;
                metrics.singleAffectedNary += fp.singleAffectedNary;
                metrics.singleAffectedUnary += fp.singleAffectedUnary;
                metrics.multiAffectedGates += fp.multiAffectedGates;
                metrics.multiAffectedXor += fp.multiAffectedXor;
                metrics.projectionSkipped += fp.projectionSkipped;
            };
            accumulateFaultProfile(stats);
            bool lateSubUsed = false;
            bool lateL1Used = false;
            if (allowLateDeep && found.empty() && !stats.targetConflict && hint >= 2 &&
                options.alternatives != OptimizeOptions::Alternatives::Wire && Clock::now() < queryDeadline) {
                auto sub = searchOptions(options, queryDeadline);
                sub.preferNativeDominatorPolarity = options.dualDominatorPolarity && !useFullDual;
                sub.mode = SatRarMode::SrarSubCircuit;
                sub.maxTrials = std::min<std::size_t>(options.maxTrials, 400);
                revision.engine.setOptions(std::move(sub));
                found = revision.engine.run();
                const auto subStats = revision.engine.statistics();
                accumulateFaultProfile(subStats);
                stats.targetConflict = stats.targetConflict || subStats.targetConflict;
                lateSubUsed = !found.empty();
            }
            if (allowLateDeep && found.empty() && !stats.targetConflict && hint >= 3 && Clock::now() < queryDeadline) {
                auto l1 = searchOptions(options, queryDeadline);
                l1.preferNativeDominatorPolarity = options.dualDominatorPolarity && !useFullDual;
                l1.mode = SatRarMode::TwoWayRarL1;
                l1.maxTrials = 200;
                revision.engine.setOptions(std::move(l1));
                found = revision.engine.run();
                const auto l1Stats = revision.engine.statistics();
                accumulateFaultProfile(l1Stats);
                stats.targetConflict = stats.targetConflict || l1Stats.targetConflict;
                lateL1Used = !found.empty();
            }
            if (options.directRedundancy && stats.targetConflict) {
                ++metrics.directRedundancyFound;
                found.push_back(
                    WireAlternative{Attachment{fault, id, "RedundantTarget", analysis::StuckAt::Zero}, aig::Literal(1)});
            }
            const auto duration = elapsed(start);
            metrics.search += std::max(0.0, duration - (metrics.preview - priorPreview));
            if (tiered) tier.querySeconds += duration;
            metrics.shallow += stats.profileShallow;
            metrics.shallowTrials += stats.shallowTrials;
            metrics.deepTrials += stats.deepTrials;
            metrics.deepRoots += stats.promotedRoots;
            metrics.shallowCutoffs += stats.shallowCutoffs;
            ++metrics.queries;
            const auto row = [&] {
                *candidates << round << '\t' << hop << '\t' << parentKey << '\t' << revision.index.name(id) << '\t'
                            << int(pin) << "\tsa" << int(stuck) << '\t';
            };
            std::size_t wireKept = 0;
            std::size_t gateKept = 0;
            struct Scored {
                const Alternative* move;
                std::string key;
                const Preview* estimate;
                bool directRemoval;
                const char* stage;
            };
            std::vector<Scored> scored;
            for (std::size_t i = 0; i < found.size(); ++i) {
                const auto& alternative = found[i];
                const bool directRemoval =
                    std::holds_alternative<WireAlternative>(alternative) &&
                    attachment(alternative).evidence == "RedundantTarget";
                if (!directRemoval && !keepAlternative(alternative, options.alternatives)) continue;
                const bool wire = std::holds_alternative<WireAlternative>(alternative);
                auto& kept = wire ? wireKept : gateKept;
                if (!rankAlternatives && kept >= options.maxAlternatives) continue;
                if (Clock::now() >= deadline) break;
                auto keyText = canonicalKey(revision.circuit(), alternative);
                const auto& estimate = preview(alternative, keyText);
                const bool deep = !lateL1Used && !lateSubUsed &&
                                  std::binary_search(stats.deepAlternativeIndices.begin(), stats.deepAlternativeIndices.end(), i);
                const auto* stage = directRemoval ? "direct" : lateL1Used ? "l1" : lateSubUsed ? "sub" : deep ? "deep" : tiered ? "shallow" : "full";
                scored.push_back({&alternative, std::move(keyText), &estimate, directRemoval, stage});
                ++kept;
            }
            if (rankAlternatives) {
                std::sort(scored.begin(), scored.end(), [&](const Scored& a, const Scored& b) {
                    if (a.estimate->gain != b.estimate->gain) return a.estimate->gain > b.estimate->gain;
                    if (options.structuralTieBreak) {
                        if (a.directRemoval != b.directRemoval) return a.directRemoval;
                        if (a.estimate->addedGates != b.estimate->addedGates) {
                            return a.estimate->addedGates < b.estimate->addedGates;
                        }
                        if (a.estimate->unlockedMffc != b.estimate->unlockedMffc) {
                            return a.estimate->unlockedMffc > b.estimate->unlockedMffc;
                        }
                        if (a.estimate->newlySingleUse != b.estimate->newlySingleUse) {
                            return a.estimate->newlySingleUse > b.estimate->newlySingleUse;
                        }
                    }
                    return a.key < b.key;
                });
            }
            wireKept = 0;
            gateKept = 0;
            for (const auto& score : scored) {
                const auto& alternative = *score.move;
                const bool wire = std::holds_alternative<WireAlternative>(alternative);
                auto& kept = wire ? wireKept : gateKept;
                if (kept >= options.maxAlternatives) continue;
                const auto gain = score.estimate->gain;
                if (candidates) {
                    row();
                    *candidates << alternativeKind(alternative) << '\t'
                                << revision.index.name(attachment(alternative).dominator) << '\t'
                                << sources(revision, alternative) << '\t' << gain << '\t'
                                << score.estimate->removed << "\tPreviewed\t" << score.key << '\t' << score.stage << '\n';
                }
                result.moves.push_back({alternative, gain, score.key, score.estimate->newlySingleUse,
                                        score.estimate->unlockedMffc, score.estimate->addedGates, score.directRemoval,
                                        score.stage});
                bestInBatch = std::max(bestInBatch, gain);
                ++kept;
                ++(wire ? metrics.wire : metrics.gate);
            }
            if (wireKept + gateKept == 0 && candidates) {
                row();
                *candidates << "\t\t\t\t\t"
                            << (stats.targetConflict ? "RedundantTarget" :
                                stats.limitReached || Clock::now() >= deadline ? "SkippedBudget" :
                                 shallowOnly || tier.opportunities > opportunitiesBefore || stats.shallowCutoffs != 0 ? "TieredPartial" :
                                "NoAlternativeFound")
                            << "\t\t\n";
            }
        }
    }
    std::sort(result.moves.begin(), result.moves.end(), [&](const Move& first, const Move& second) {
        if (first.gain != second.gain) return first.gain > second.gain;
        if (options.structuralTieBreak) {
            if (first.directRemoval != second.directRemoval) return first.directRemoval;
            if (first.addedGates != second.addedGates) return first.addedGates < second.addedGates;
            if (first.unlockedMffc != second.unlockedMffc) return first.unlockedMffc > second.unlockedMffc;
            if (first.newlySingleUse != second.newlySingleUse) return first.newlySingleUse > second.newlySingleUse;
        }
        return first.key < second.key;
    });
    return result;
}

struct Path {
    const Move* first;
    std::optional<Move> second;
    int gain;
};

std::vector<PinKey> childPins(const Revision& child, const std::vector<std::uint32_t>& triggers,
                              const std::vector<std::uint32_t>& touched, const std::vector<PinKey>& first,
                              const PinQueue& queue, std::size_t limit, bool causalOnly) {
    std::vector<PinKey> pins;
    std::unordered_set<PinKey> seen;
    const auto add = [&](PinKey key) {
        if (pins.size() >= limit || !seen.insert(key).second) return;
        const auto id = child.circuit().findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
        if (id == aig::kInvalidNodeId || !child.circuit().nodes()[id].isLogic() || !child.index.live(id)) return;
        const auto inputs = child.circuit().nodes()[id].inputLiterals();
        const auto pin = static_cast<std::uint8_t>(key);
        if (pin < inputs.size() && !inputs[pin].isConstant()) pins.push_back(key);
    };
    const auto addVars = [&](const std::vector<std::uint32_t>& vars, std::size_t cap) {
        for (const auto var : vars) {
            if (pins.size() >= cap) break;
            const auto id = child.circuit().findNodeByAigVar(var);
            if (id == aig::kInvalidNodeId || !child.circuit().nodes()[id].isLogic() || !child.index.live(id)) continue;
            const auto inputs = child.circuit().nodes()[id].inputLiterals();
            for (std::size_t pin = 0; pin < inputs.size() && pins.size() < cap; ++pin) {
                add(pinKey(var, static_cast<std::uint8_t>(pin)));
            }
        }
    };
    if (causalOnly) {
        addVars(triggers, limit);
        addVars(touched, limit);
        return pins;
    }
    const auto localLimit = std::max<std::size_t>(1, limit * 3 / 4);
    addVars(touched, localLimit);
    for (const auto key : queue.sample(limit * 2)) add(key);
    for (const auto key : first) add(key);
    return pins;
}

NativeRewrite rewrite(const Revision& parent, const Move& move, bool absorbIntoDominator) {
    NativeRewrite patch(parent.index);
    patch.add(move.alternative, absorbIntoDominator);
    patch.remove(attachment(move.alternative).target);
    return patch;
}

struct ChosenPaths {
    std::vector<Path> paths;
    const Move* cachedMove = nullptr;
    std::unique_ptr<Revision> cachedChild;
};

ChosenPaths choosePaths(const std::vector<Move>& moves, const std::vector<PinKey>& firstPins,
                        const Revision& parent, const PinQueue& queue, const OptimizeOptions& options,
                        Clock::time_point deadline, std::size_t round, Metrics& metrics,
                        std::ostream* candidates, bool fullDualPolarity = false) {
    ChosenPaths chosen;
    auto& paths = chosen.paths;
    for (const auto& move : moves) {
        if (move.gain > 0) paths.push_back({&move, std::nullopt, move.gain});
    }
    if (options.policy == OptimizeOptions::Policy::Lookahead2) {
        const auto lookaheadStart = Clock::now();
        int cachedBestGain = -1000000;
        const auto negBucketIndex = [](const Move& move) -> std::size_t {
            const bool isWire = std::holds_alternative<WireAlternative>(move.alternative);
            const bool highMffc = move.unlockedMffc + move.gain >= 1;
            return (isWire ? 2u : 0u) + (highMffc ? 1u : 0u);
        };
        const auto negMoveScore = [&](const Move& move) -> double {
            const auto& bucket = metrics.negBuckets[negBucketIndex(move)];
            const double prob = (static_cast<double>(bucket.wins) + 0.5) / (static_cast<double>(bucket.attempts) + 2.0);
            const double meanGain = (bucket.netGain + 1.0) / (static_cast<double>(bucket.wins) + 1.0);
            const double potential =
                1.0 + 0.5 * static_cast<double>(std::max(0, move.unlockedMffc + move.gain)) +
                0.25 * static_cast<double>(std::min<std::size_t>(move.newlySingleUse, 4));
            return prob * meanGain * potential + 0.1 * static_cast<double>(move.gain);
        };
        const auto expand = [&](const Move& move, Clock::time_point childDeadline, const char* childKind,
                                std::size_t slotIndex, bool causalOnly) -> int {
            const auto childStart = Clock::now();
            const double budgetS = std::max(0.0, std::chrono::duration<double>(childDeadline - childStart).count());
            auto patch = rewrite(parent, move, options.absorbDominator);
            const auto rebuildStart = Clock::now();
            auto child = std::make_unique<Revision>(patch.materialize(), options.cacheDominatorProjections);
            const double rebuildS = elapsed(rebuildStart);
            metrics.revisionRebuild += rebuildS;
            ++metrics.revisionRebuilds;
            const auto triggers = causalOnly ? patch.triggerVariables() : std::vector<std::uint32_t>{};
            const auto pins =
                childPins(*child, triggers, patch.affectedVariables(), firstPins, queue, options.batch2, causalOnly);
            auto result = searchPins(*child, pins, options, childDeadline, round, 2, move.key, metrics, candidates,
                                     false, fullDualPolarity);
            std::size_t kept = 0;
            int bestSecondGain = 0;
            int bestPathGain = 0;
            for (auto& second : result.moves) {
                if (second.gain <= 0 || move.gain + second.gain <= 0) break;
                const auto gain = move.gain + second.gain;
                if (kept == 0) {
                    bestSecondGain = second.gain;
                    bestPathGain = gain;
                }
                paths.push_back({&move, std::move(second), gain});
                if (++kept >= options.cecShortlist) break;
            }
            const double actualS = elapsed(childStart);
            const bool truncated = result.consumed < pins.size() || Clock::now() >= childDeadline;
            ++metrics.lookaheadChildren;
            if (truncated) ++metrics.lookaheadTruncated;
            if (move.gain == 0 && kept > 0) ++metrics.zeroGainPositivePaths;
            if (move.gain < 0 && kept > 0) ++metrics.negGainPositivePaths;
            if (metrics.lookaheadLog) {
                *metrics.lookaheadLog << round << '\t' << slotIndex << '\t' << childKind << '\t' << move.gain << '\t'
                                      << budgetS << '\t' << actualS << '\t' << rebuildS << '\t' << result.consumed
                                      << '\t' << pins.size() << '\t' << (truncated ? 1 : 0) << '\t' << bestSecondGain
                                      << '\t' << bestPathGain << '\t' << move.key << '\n';
            }
            if (options.width == 1) {
                const int effectiveGain = std::max(move.gain, bestPathGain);
                if (!chosen.cachedChild || effectiveGain > cachedBestGain) {
                    cachedBestGain = effectiveGain;
                    chosen.cachedMove = &move;
                    chosen.cachedChild = std::move(child);
                }
            }
            return bestPathGain;
        };

        const Move* reserved = nullptr;
        std::size_t eligible = 0;
        std::size_t positiveCount = 0;
        int bestPositiveGain = 0;
        for (const auto& move : moves) {
            if (move.gain < 0) break;
            ++eligible;
            if (move.gain > 0) {
                ++positiveCount;
                bestPositiveGain = std::max(bestPositiveGain, move.gain);
            }
            if (move.gain == 0 &&
                (!reserved || (move.directRemoval != reserved->directRemoval
                                   ? move.directRemoval
                                   : move.newlySingleUse > reserved->newlySingleUse))) {
                reserved = &move;
            }
        }
        const bool allowReserve =
            options.reserveZeroGainLookahead &&
            (!options.adaptiveZeroGainLookahead || bestPositiveGain <= 1 || positiveCount < options.width);
        if (!allowReserve) reserved = nullptr;
        const auto slots = std::min(eligible, options.width);
        std::size_t explored = 0;
        const bool deferReservedAfterPositive =
            options.adaptiveZeroGainLookahead && options.width == 1 && positiveCount > 0 && reserved != nullptr;
        if (reserved && !deferReservedAfterPositive && Clock::now() < deadline && slots > 0) {
            const auto now = Clock::now();
            const auto share = (deadline - now) / static_cast<Clock::duration::rep>(slots);
            ++metrics.zeroGainReserved;
            ++explored;
            (void)expand(*reserved, now + share, "reserved_zero", explored, options.causalZeroLookahead);
        }
        for (const auto& move : moves) {
            const auto now = Clock::now();
            if (now >= deadline || move.gain < 0 || explored >= slots) break;
            if (&move == reserved) continue;
            const auto remainingSlots = slots - explored;
            const auto childDeadline =
                options.equalLookaheadShare
                    ? now + (deadline - now) / static_cast<Clock::duration::rep>(remainingSlots)
                    : deadline;
            ++explored;
            const bool causalOnly = move.gain == 0 && options.causalZeroLookahead;
            (void)expand(move, childDeadline, move.gain == 0 ? "zero" : "positive", explored, causalOnly);
        }
        if (deferReservedAfterPositive && Clock::now() < deadline) {
            ++metrics.zeroGainReserved;
            ++explored;
            (void)expand(*reserved, deadline, "reserved_zero", explored, true);
        }
        if (options.negativeLookaheadFloor < 0 && paths.empty() && Clock::now() < deadline) {
            const Move* bestNeg = nullptr;
            double bestNegScore = -1.0;
            for (const auto& move : moves) {
                if (move.gain >= 0) continue;
                if (move.gain < options.negativeLookaheadFloor) break;
                const bool isWire = std::holds_alternative<WireAlternative>(move.alternative);
                if (!isWire && move.unlockedMffc <= 0 && move.newlySingleUse == 0) continue;
                const double score = negMoveScore(move);
                if (!bestNeg || score > bestNegScore + 1e-12 ||
                    (std::abs(score - bestNegScore) <= 1e-12 && move.key < bestNeg->key)) {
                    bestNeg = &move;
                    bestNegScore = score;
                }
            }
            if (bestNeg) {
                ++metrics.negGainExplored;
                ++explored;
                const int bestNet = expand(*bestNeg, deadline, "negative_fallback", explored, true);
                auto& bucket = metrics.negBuckets[negBucketIndex(*bestNeg)];
                ++bucket.attempts;
                if (bestNet > 0) {
                    ++bucket.wins;
                    bucket.netGain += bestNet;
                }
            }
        }
        metrics.lookahead += elapsed(lookaheadStart);
    }
    std::sort(paths.begin(), paths.end(), [&](const Path& first, const Path& second) {
        if (first.gain != second.gain) return first.gain > second.gain;
        if (first.second.has_value() != second.second.has_value()) return !first.second;
        if (options.structuralTieBreak) {
            const auto firstAdded = first.first->addedGates + (first.second ? first.second->addedGates : 0u);
            const auto secondAdded = second.first->addedGates + (second.second ? second.second->addedGates : 0u);
            if (firstAdded != secondAdded) return firstAdded < secondAdded;
            if (first.first->directRemoval != second.first->directRemoval) return first.first->directRemoval;
        }
        if (first.first->key != second.first->key) return first.first->key < second.first->key;
        return first.second && first.second->key < second.second->key;
    });
    return chosen;
}

struct VerifiedMove {
    aig::Circuit circuit;
    std::string aigerBytes;
    std::vector<std::uint32_t> touched;
    std::vector<std::string> removed;
    std::string target;
    std::string at;
    std::string source;
};

std::optional<VerifiedMove> verifyMove(const Revision& parent, const Move& move, const OptimizeOptions& options,
                                       const EquivalenceChecker& checker, Clock::time_point deadline,
                                       OptimizeSummary& summary, Metrics& metrics, std::ostream& log) {
    if (Clock::now() >= deadline) return std::nullopt;
    NativeRewrite patch(parent.index);
    patch.add(move.alternative, options.absorbDominator);
    const auto& where = attachment(move.alternative);
    if (options.checkpointOnlyCec) {
        patch.remove(where.target);
        auto child = patch.materialize();
        if (parent.index.gateCount() - patch.gateCount() != move.gain ||
            int(aig::BenchWriter::gateCount(child)) != patch.gateCount()) {
            log << "status=GainMismatch key=" << move.key << '\n';
            return std::nullopt;
        }
        return VerifiedMove{std::move(child), {}, patch.affectedVariables(), patch.removedGates(),
                            parent.index.name(where.target.wire.destination), parent.index.name(where.dominator),
                            sources(parent, move.alternative)};
    }
    std::optional<aig::Circuit> addedStorage;
    const aig::Circuit* addedPtr = &parent.circuit();
    if (!move.directRemoval) {
        addedStorage = patch.materialize();
        addedPtr = &*addedStorage;
    }
    patch.remove(where.target);
    auto child = patch.materialize();
    if (parent.index.gateCount() - patch.gateCount() != move.gain ||
        int(aig::BenchWriter::gateCount(child)) != patch.gateCount()) {
        log << "status=GainMismatch key=" << move.key << '\n';
        return std::nullopt;
    }
    const auto start = Clock::now();
    const auto& parentAiger = parent.cachedAiger(metrics.aigerWrite);
    const auto childSerStart = Clock::now();
    auto childAiger = EquivalenceChecker::serializeBinaryAiger(child);
    metrics.aigerWrite += elapsed(childSerStart);
    const std::string* addedAiger = move.directRemoval ? &parentAiger : nullptr;
    const auto proof = checker.checkAll(
        {{&parent.circuit(), addedPtr, &parentAiger, addedAiger}, {addedPtr, &child, addedAiger, &childAiger}}, 10,
        deadline);
    const auto cecElapsed = elapsed(start);
    metrics.cec += cecElapsed;
    metrics.moveCec += cecElapsed;
    for (const auto& item : proof) {
        metrics.aigerWrite += item.aigerWriteSeconds;
        metrics.abcRun += item.abcRunSeconds;
    }
    summary.cecCalls += proof.size();
    log << "cec key=" << move.key << " addition=" << equivalenceVerdictName(proof[0].verdict)
        << " removal=" << equivalenceVerdictName(proof[1].verdict) << '\n';
    if (proof[0].verdict != EquivalenceVerdict::Equivalent || proof[1].verdict != EquivalenceVerdict::Equivalent) {
        return std::nullopt;
    }
    return VerifiedMove{std::move(child), std::move(childAiger), patch.affectedVariables(), patch.removedGates(),
                        parent.index.name(where.target.wire.destination), parent.index.name(where.dominator),
                        sources(parent, move.alternative)};
}

bool sameBoundary(const aig::BenchBoundary& first, const aig::BenchBoundary& second) {
    if (first.inputs != second.inputs || first.outputs.size() != second.outputs.size() ||
        first.flipFlops.size() != second.flipFlops.size()) return false;
    for (std::size_t i = 0; i < first.outputs.size(); ++i) {
        if (first.outputs[i].name != second.outputs[i].name || first.outputs[i].poIndex != second.outputs[i].poIndex) return false;
    }
    for (std::size_t i = 0; i < first.flipFlops.size(); ++i) {
        const auto& a = first.flipFlops[i];
        const auto& b = second.flipFlops[i];
        if (a.q != b.q || a.d != b.d || a.dPoIndex != b.dPoIndex) return false;
    }
    return true;
}

enum class CheckpointOutcome { Published, TransientFailure, HardFailure };

struct CheckpointStats {
    double serializeSeconds = 0.0;
    double cecSeconds = 0.0;
};

CheckpointOutcome checkpoint(const aig::Circuit& original, const std::string& originalAiger, const aig::Circuit& child,
                             int expectedGates, const std::string& output, const EquivalenceChecker& checker,
                             std::uint32_t timeoutSeconds, Clock::time_point deadline, Clock::time_point started,
                             OptimizeSummary& summary, Metrics& metrics, CheckpointStats& lastStats,
                             std::ostream& log) {
    if (Clock::now() >= deadline) return CheckpointOutcome::TransientFailure;
    const auto checkpointStart = Clock::now();
    const auto serializeStart = Clock::now();
    const auto text = aig::BenchWriter::write(child);
    const auto temporary = output + "." + std::to_string(Clock::now().time_since_epoch().count()) + ".tmp";
    const auto removeTemp = [&] {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    };
    {
        std::ofstream file(temporary, std::ios::binary);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        if (!file) {
            removeTemp();
            metrics.serialize += elapsed(serializeStart);
            metrics.checkpoint += elapsed(checkpointStart);
            log << "status=CheckpointWriteFailed gate_count=" << expectedGates << '\n';
            return CheckpointOutcome::TransientFailure;
        }
    }
    std::optional<aig::Circuit> reloaded;
    try {
        reloaded = aig::BenchParser::parseFile(temporary);
    } catch (const std::exception& ex) {
        removeTemp();
        metrics.serialize += elapsed(serializeStart);
        metrics.checkpoint += elapsed(checkpointStart);
        log << "status=CheckpointReloadFailed gate_count=" << expectedGates << " message=" << ex.what() << '\n';
        return CheckpointOutcome::HardFailure;
    }
    const double serializeElapsed = elapsed(serializeStart);
    metrics.serialize += serializeElapsed;
    if (int(reloaded->stats().gateCount()) != expectedGates ||
        !sameBoundary(original.benchBoundary(), reloaded->benchBoundary())) {
        removeTemp();
        log << "status=RoundTripMismatch expected_gates=" << expectedGates
            << " actual_gates=" << reloaded->stats().gateCount() << '\n';
        metrics.checkpoint += elapsed(checkpointStart);
        return CheckpointOutcome::HardFailure;
    }
    const auto start = Clock::now();
    const auto proof = checker.checkAll({{&original, &*reloaded, &originalAiger, nullptr}}, timeoutSeconds, deadline);
    const auto result = proof.empty() ? EquivalenceResult{} : proof.front();
    const auto cecElapsed = elapsed(start);
    metrics.cec += cecElapsed;
    metrics.checkpointCec += cecElapsed;
    metrics.aigerWrite += result.aigerWriteSeconds;
    metrics.abcRun += result.abcRunSeconds;
    ++summary.cecCalls;
    lastStats.serializeSeconds = serializeElapsed;
    lastStats.cecSeconds = cecElapsed;
    const auto report = [&](bool published) {
        log << "checkpoint gate_count=" << expectedGates << " cec=" << equivalenceVerdictName(result.verdict)
            << " published=" << published << " elapsed_s=" << elapsed(started) << '\n';
    };
    if (result.verdict != EquivalenceVerdict::Equivalent || Clock::now() >= deadline) {
        removeTemp();
        report(false);
        metrics.checkpoint += elapsed(checkpointStart);
        if (result.verdict == EquivalenceVerdict::NotEquivalent ||
            result.verdict == EquivalenceVerdict::InvalidInput) {
            return CheckpointOutcome::HardFailure;
        }
        return CheckpointOutcome::TransientFailure;
    }
    const auto renameStart = Clock::now();
    std::error_code error;
    std::filesystem::rename(temporary, output, error);
    if (error) {
        removeTemp();
        metrics.serialize += elapsed(renameStart);
        metrics.checkpoint += elapsed(checkpointStart);
        log << "status=CheckpointRenameFailed gate_count=" << expectedGates << " message=" << error.message() << '\n';
        return CheckpointOutcome::TransientFailure;
    }
    metrics.serialize += elapsed(renameStart);
    report(true);
    metrics.checkpoint += elapsed(checkpointStart);
    return CheckpointOutcome::Published;
}

std::string formatTraceMove(const Move& move, const VerifiedMove& verified, std::size_t round, int hop, int total,
                            const char* policy, bool checkpointOnlyCec) {
    const auto& target = attachment(move.alternative).target;
    std::string line;
    line.reserve(160);
    line += std::to_string(round);
    line.push_back('\t');
    line += policy;
    line.push_back('\t');
    line += std::to_string(hop);
    line.push_back('\t');
    line += verified.target;
    line.push_back('\t');
    line += std::to_string(int(target.wire.inputPin));
    line += "\tsa";
    line += std::to_string(int(target.stuckAt));
    line.push_back('\t');
    line += alternativeKind(move.alternative);
    line.push_back('\t');
    line += verified.at;
    line.push_back('\t');
    line += verified.source;
    line.push_back('\t');
    line += std::to_string(move.gain);
    line.push_back('\t');
    line += std::to_string(total);
    line.push_back('\t');
    line += join(verified.removed);
    line.push_back('\t');
    line += move.key;
    line += checkpointOnlyCec ? "\tdeferred\tdeferred\t" : "\tequivalent\tequivalent\t";
    line += move.stage;
    line.push_back('\n');
    return line;
}

OptimizeSummary optimize(aig::Circuit circuit, const OptimizeOptions& options, std::ostream& log,
                         const std::string& output, Clock::time_point started) {
    if (!std::isfinite(options.limitSeconds) || options.limitSeconds <= 0 ||
        !std::isfinite(options.roundBudgetSeconds) || options.roundBudgetSeconds <= 0 ||
        !std::isfinite(options.checkpointIntervalSeconds) || options.checkpointIntervalSeconds < 0 ||
        !std::isfinite(options.stallSeconds) || options.stallSeconds < 0 ||
        options.negativeLookaheadFloor > 0 || options.negativeLookaheadFloor < -4 ||
        options.checkpointEveryCommits == 0 || options.batch1 == 0 || options.batch2 == 0 || options.width == 0 ||
        options.cecShortlist == 0 || options.maxAlternatives == 0) {
        throw std::invalid_argument("optimizer needs a positive finite time and nonzero search limits");
    }
    OptimizeSummary summary;
    summary.status = "NoCertifiedResult";
    const auto deadline = started + seconds(options.limitSeconds);
    const auto verifyUntil = deadline - seconds(std::min(0.25, options.limitSeconds * 0.08));
    const double baseReserve = std::min(options.checkpointEveryCommits > 1 ? 5.0 : 3.0, options.limitSeconds * 0.2);
    CheckpointStats lastCkptStats;
    const auto currentSearchUntil = [&]() {
        const double adaptive =
            std::max(baseReserve, 3.0 * lastCkptStats.cecSeconds + lastCkptStats.serializeSeconds + 1.0);
        const double maxReserve = std::max(baseReserve, options.limitSeconds * 0.15);
        return deadline - seconds(std::min(adaptive, maxReserve));
    };
    const auto currentCkptTimeout = [&]() -> std::uint32_t {
        const double needed = std::max(10.0, 3.0 * lastCkptStats.cecSeconds + 5.0);
        return static_cast<std::uint32_t>(std::ceil(std::min(needed, 60.0)));
    };
    auto current = std::make_unique<Revision>(std::move(circuit), options.cacheDominatorProjections);
    const auto original = current->circuit().clone();
    summary.gatesBefore = static_cast<std::size_t>(current->index.gateCount());
    summary.gatesAfter = summary.gatesBefore;
    Metrics metrics;
    const auto originalAiger = current->cachedAiger(metrics.aigerWrite);
    EquivalenceChecker checker;
    std::ofstream candidatesFile;
    std::ostream* candidates = nullptr;
    if (!options.compactLogs) {
        candidatesFile.open(output + ".candidates.tsv");
        if (!candidatesFile) throw std::runtime_error("cannot open optimizer logs");
        candidatesFile << "round\thop\tparent_key\ttarget_gate\tpin\tpolarity\talt_kind\tattachment\talt_sources\t"
                          "preview_gain\tdeleted_gates\tstatus\tkey\tstage\n";
        candidates = &candidatesFile;
    }
    std::ofstream trace(output + ".rounds.tsv");
    if (!trace) throw std::runtime_error("cannot open optimizer logs");
    trace << "round\tpolicy\thop\ttarget_gate\tpin\tpolarity\talt_kind\tattachment\talt_sources\t"
             "gain\tpath_gain\tdeleted_gates\tkey\taddition_cec\tremoval_cec\tstage\n";
    std::ofstream tiers;
    if (!options.compactLogs && options.gateSearch == OptimizeOptions::GateSearch::Tiered &&
        options.alternatives != OptimizeOptions::Alternatives::Wire) {
        tiers.open(output + ".tiers.tsv");
        if (!tiers) throw std::runtime_error("cannot open tiered search log");
        tiers << "round\thop\tparent_key\ttarget_gate\tpin\tpolarity\tattachment\trelease_hint\t"
                 "available_roots\tsignaled_roots\tshallow_gain\tprevious_batch_best\texpected_gain_per_s\t"
                 "requested_roots\tmarginal_gain\tdeep_s\tstatus\n";
        metrics.tierLog = &tiers;
    }
    std::ofstream lookaheadTrace;
    if (options.policy == OptimizeOptions::Policy::Lookahead2) {
        lookaheadTrace.open(output + ".lookahead.tsv");
        if (!lookaheadTrace) throw std::runtime_error("cannot open lookahead log");
        lookaheadTrace << "round\tslot\tchild_kind\tmove_gain\tbudget_s\tactual_s\trebuild_s\t"
                          "pins_consumed\tpins_total\ttruncated\tbest_second_gain\tbest_path_gain\tmove_key\n";
        metrics.lookaheadLog = &lookaheadTrace;
    }
    if (checkpoint(original, originalAiger, current->circuit(), current->index.gateCount(), output, checker,
                   currentCkptTimeout(), verifyUntil, started, summary, metrics, lastCkptStats,
                   log) != CheckpointOutcome::Published) {
        return summary;
    }
    summary.status = "CertifiedBaseline";
    auto lastCheckpointAt = Clock::now();
    auto lastBestImprovementAt = Clock::now();
    auto lastBacktrackAt = started;
    std::size_t inMemoryCommits = 0;
    std::size_t commitsSinceCheckpoint = 0;
    std::size_t passCommits = 0;
    std::size_t passNumber = 1;
    std::size_t revisionId = 0;
    std::size_t bestCertifiedGates = summary.gatesBefore;
    std::size_t bestSeenGates = summary.gatesBefore;
    bool currentBacktrackWon = false;
    aig::Circuit lastCertifiedCircuit = original.clone();
    std::size_t lastCertifiedCommits = 0;
    std::size_t consecutiveEmptyRounds = 0;
    std::size_t consecutiveCommits = 0;
    std::size_t currentBatch1 = options.batch1;
    std::size_t commitsSinceBranchSave = 0;
    bool periodicHardFailure = false;
    struct SavedPath {
        Move first;
        std::optional<Move> second;
        int gain = 0;
    };
    struct BranchPoint {
        aig::Circuit circuit;
        std::size_t revisionId = 0;
        std::size_t round = 0;
        int gates = 0;
        std::vector<SavedPath> untried;
        std::uint32_t seed = 1;
    };
    std::deque<BranchPoint> branchStack;
    std::set<std::tuple<std::size_t, std::string, std::string>> triedBacktrackPaths;
    std::vector<std::string> pendingTrace;
    const auto flushPendingTrace = [&]() {
        for (const auto& line : pendingTrace) trace << line;
        pendingTrace.clear();
        trace.flush();
    };
    const auto publishCurrentCheckpoint = [&]() -> CheckpointOutcome {
        const auto count = current->index.gateCount();
        if (static_cast<std::size_t>(count) >= bestCertifiedGates) {
            return CheckpointOutcome::Published;
        }
        const auto outcome = checkpoint(original, originalAiger, current->circuit(), count, output, checker,
                                        currentCkptTimeout(), verifyUntil, started, summary, metrics, lastCkptStats,
                                        log);
        if (outcome == CheckpointOutcome::Published) {
            flushPendingTrace();
            lastCheckpointAt = Clock::now();
            commitsSinceCheckpoint = 0;
            bestCertifiedGates = static_cast<std::size_t>(count);
            lastCertifiedCircuit = current->circuit().clone();
            lastCertifiedCommits = inMemoryCommits;
            summary.gatesAfter = bestCertifiedGates;
            summary.commits = inMemoryCommits;
            summary.status = "CertifiedImprovement";
        }
        return outcome;
    };
    const auto indexStart = Clock::now();
    PinQueue queue(*current, options.seed);
    metrics.scheduling += elapsed(indexStart);
    const char* policy = options.policy == OptimizeOptions::Policy::Greedy ? "greedy" : "lookahead2";
    const auto rollbackToLastCertified = [&](const char* reason) {
        const auto badGates = current->index.gateCount();
        const auto droppedCommits = commitsSinceCheckpoint;
        pendingTrace.clear();
        const auto rebStart = Clock::now();
        current = std::make_unique<Revision>(lastCertifiedCircuit.clone(), options.cacheDominatorProjections);
        ++revisionId;
        metrics.revisionRebuild += elapsed(rebStart);
        ++metrics.revisionRebuilds;
        inMemoryCommits = lastCertifiedCommits;
        commitsSinceCheckpoint = 0;
        bestSeenGates = bestCertifiedGates;
        ++metrics.checkpointRollbacks;
        const auto qStart = Clock::now();
        queue = PinQueue(*current, options.seed + static_cast<std::uint32_t>(metrics.checkpointRollbacks * 31 + passNumber));
        metrics.scheduling += elapsed(qStart);
        log << "status=CheckpointRollback reason=" << reason << " certified_gates=" << bestCertifiedGates
            << " bad_gates=" << badGates << " dropped_commits=" << droppedCommits
            << " rollbacks=" << metrics.checkpointRollbacks << " elapsed_s=" << elapsed(started) << '\n';
        if (metrics.checkpointRollbacks >= 3) {
            periodicHardFailure = true;
        }
    };
    const auto tryBacktrack = [&]() -> bool {
        if (options.backtrackDepth == 0 || metrics.backtracks >= options.maxBacktracks || branchStack.empty()) {
            return false;
        }
        if (commitsSinceCheckpoint > 0 && static_cast<std::size_t>(current->index.gateCount()) < bestCertifiedGates &&
            !periodicHardFailure) {
            const auto outcome = publishCurrentCheckpoint();
            if (outcome == CheckpointOutcome::HardFailure) {
                if (options.checkpointOnlyCec) {
                    rollbackToLastCertified("BacktrackPreCheckpoint");
                } else {
                    periodicHardFailure = true;
                }
                return false;
            }
            if (outcome != CheckpointOutcome::Published) {
                return false;
            }
        }
        while (!branchStack.empty() && Clock::now() < currentSearchUntil()) {
            auto bp = std::move(branchStack.back());
            branchStack.pop_back();
            while (!bp.untried.empty() && Clock::now() < currentSearchUntil()) {
                auto alt = std::move(bp.untried.front());
                bp.untried.erase(bp.untried.begin());
                const std::string secondKey = alt.second ? alt.second->key : std::string{};
                if (!triedBacktrackPaths.emplace(bp.revisionId, alt.first.key, secondKey).second) {
                    continue;
                }
                const auto rebuildStart = Clock::now();
                auto restored = std::make_unique<Revision>(bp.circuit.clone(), options.cacheDominatorProjections);
                metrics.revisionRebuild += elapsed(rebuildStart);
                ++metrics.revisionRebuilds;
                const auto moveDeadline = currentSearchUntil();
                auto one = verifyMove(*restored, alt.first, options, checker, moveDeadline, summary, metrics, log);
                if (!one) continue;
                const auto reb1 = Clock::now();
                auto child = std::make_unique<Revision>(std::move(one->circuit), options.cacheDominatorProjections,
                                                        std::move(one->aigerBytes));
                metrics.revisionRebuild += elapsed(reb1);
                ++metrics.revisionRebuilds;
                std::optional<VerifiedMove> two;
                if (alt.second) {
                    const auto& w2 = attachment(alt.second->alternative);
                    const auto dst = w2.target.wire.destination;
                    const auto dom2 = w2.dominator;
                    const auto& cNodes = child->circuit().nodes();
                    if (dst >= cNodes.size() || !cNodes[dst].isLogic() ||
                        w2.target.wire.inputPin >= cNodes[dst].inputLiterals().size() ||
                        dom2 >= cNodes.size() || !cNodes[dom2].isLogic()) {
                        continue;
                    }
                    two = verifyMove(*child, *alt.second, options, checker, moveDeadline, summary, metrics, log);
                    if (!two) continue;
                    const auto reb2 = Clock::now();
                    child = std::make_unique<Revision>(std::move(two->circuit), options.cacheDominatorProjections,
                                                       std::move(two->aigerBytes));
                    metrics.revisionRebuild += elapsed(reb2);
                    ++metrics.revisionRebuilds;
                }
                const auto count = child->index.gateCount();
                if (restored->index.gateCount() - count != alt.gain) continue;
                if (!bp.untried.empty()) branchStack.push_back(std::move(bp));
                const auto fromGates = current->index.gateCount();
                const auto steps = alt.second ? 2u : 1u;
                pendingTrace.clear();
                pendingTrace.push_back(
                    formatTraceMove(alt.first, *one, summary.rounds, 1, alt.gain, policy, options.checkpointOnlyCec));
                if (two) {
                    pendingTrace.push_back(formatTraceMove(*alt.second, *two, summary.rounds, 2, alt.gain, policy,
                                                           options.checkpointOnlyCec));
                }
                current = std::move(child);
                ++revisionId;
                inMemoryCommits += steps;
                commitsSinceCheckpoint = steps;
                passCommits = steps;
                consecutiveEmptyRounds = 0;
                consecutiveCommits = 1;
                currentBatch1 = options.batch1;
                ++metrics.backtracks;
                currentBacktrackWon = false;
                lastBacktrackAt = Clock::now();
                const auto qStart = Clock::now();
                queue = PinQueue(*current, options.seed + static_cast<std::uint32_t>(metrics.backtracks * 17 + passNumber));
                metrics.scheduling += elapsed(qStart);
                if (static_cast<std::size_t>(count) < bestSeenGates) {
                    bestSeenGates = static_cast<std::size_t>(count);
                    lastBestImprovementAt = Clock::now();
                    if (bestSeenGates < bestCertifiedGates) {
                        ++metrics.postBacktrackImprovements;
                        if (!currentBacktrackWon) {
                            currentBacktrackWon = true;
                            ++metrics.backtrackWins;
                        }
                    }
                }
                log << "backtrack=" << metrics.backtracks << " round=" << summary.rounds << " from_gates=" << fromGates
                    << " restored_gates=" << restored->index.gateCount() << " to_gates=" << count
                    << " best_certified=" << bestCertifiedGates << " alt_key=" << alt.first.key
                    << " elapsed_s=" << elapsed(started) << '\n';
                return true;
            }
        }
        return false;
    };
    while (Clock::now() < currentSearchUntil() && !periodicHardFailure &&
           (options.maxCommits == 0 || inMemoryCommits < options.maxCommits)) {
        if (options.stallSeconds > 0.0 && elapsed(lastBestImprovementAt) >= options.stallSeconds) {
            log << "status=StallStop stall_s=" << elapsed(lastBestImprovementAt)
                << " best_gates=" << bestSeenGates << " certified_gates=" << bestCertifiedGates
                << " elapsed_s=" << elapsed(started) << '\n';
            break;
        }
        const auto searchUntil = currentSearchUntil();
        if (options.backtrackDepth > 0 &&
            (consecutiveEmptyRounds >= options.backtrackStallRounds ||
             (options.stallSeconds > 0.0 && elapsed(lastBestImprovementAt) >= options.stallSeconds * 0.5 &&
              elapsed(lastBacktrackAt) >= std::max(30.0, options.stallSeconds * 0.15)))) {
            if (tryBacktrack()) continue;
        }
        const auto queueStart = Clock::now();
        auto pins = queue.take(currentBatch1);
        if (pins.empty()) {
            if (options.multiPass && passCommits > 0 && Clock::now() < searchUntil) {
                ++passNumber;
                passCommits = 0;
                queue = PinQueue(*current, options.seed + static_cast<std::uint32_t>(passNumber - 1));
                pins = queue.take(currentBatch1);
                log << "pass=" << passNumber << " gates=" << current->index.gateCount()
                    << " certified_gates=" << summary.gatesAfter << " elapsed_s=" << elapsed(started) << '\n';
            }
            metrics.scheduling += elapsed(queueStart);
            if (pins.empty()) {
                if (tryBacktrack()) continue;
                break;
            }
        } else {
            metrics.scheduling += elapsed(queueStart);
        }
        ++summary.rounds;
        const auto batchUntil = std::min(searchUntil, Clock::now() + seconds(options.roundBudgetSeconds));
        const auto firstUntil = options.policy == OptimizeOptions::Policy::Lookahead2
                                    ? std::min(batchUntil, Clock::now() + seconds(options.roundBudgetSeconds * 0.5))
                                    : batchUntil;
        const bool allowLateDeep = options.lateDeepSearch && (passNumber >= 2 || consecutiveEmptyRounds >= 6);
        const bool fullDualPolarity = options.dualDominatorPolarity && (passNumber >= 2 || consecutiveEmptyRounds >= 4);
        auto first = searchPins(*current, pins, options, firstUntil, summary.rounds, 1,
                                "revision:" + std::to_string(inMemoryCommits), metrics, candidates, allowLateDeep,
                                fullDualPolarity);
        auto chosen = choosePaths(first.moves, pins, *current, queue, options, batchUntil,
                                  summary.rounds, metrics, candidates, fullDualPolarity);
        const auto& paths = chosen.paths;
        for (std::size_t i = first.consumed; i < pins.size(); ++i) queue.retry(*current, pins[i]);
        bool accepted = false;
        std::size_t attempts = 0;
        for (std::size_t pathIdx = 0; pathIdx < paths.size(); ++pathIdx) {
            const auto& path = paths[pathIdx];
            const auto moveDeadline = currentSearchUntil();
            if (Clock::now() >= moveDeadline || attempts >= options.cecShortlist) break;
            const auto steps = path.second ? 2u : 1u;
            if (options.maxCommits != 0 && inMemoryCommits + steps > options.maxCommits) continue;
            ++attempts;
            auto one = verifyMove(*current, *path.first, options, checker, moveDeadline, summary, metrics, log);
            if (!one) continue;
            std::unique_ptr<Revision> child;
            if (chosen.cachedChild && chosen.cachedMove == path.first) {
                child = std::move(chosen.cachedChild);
                child->setCachedAiger(std::move(one->aigerBytes));
            } else {
                const auto rebuildOneStart = Clock::now();
                child = std::make_unique<Revision>(std::move(one->circuit), options.cacheDominatorProjections,
                                                   std::move(one->aigerBytes));
                metrics.revisionRebuild += elapsed(rebuildOneStart);
                ++metrics.revisionRebuilds;
            }
            auto touched = one->touched;
            std::optional<VerifiedMove> two;
            if (path.second) {
                two = verifyMove(*child, *path.second, options, checker, moveDeadline, summary, metrics, log);
                if (!two) continue;
                touched.insert(touched.end(), two->touched.begin(), two->touched.end());
                const auto rebuildTwoStart = Clock::now();
                child = std::make_unique<Revision>(std::move(two->circuit), options.cacheDominatorProjections,
                                                   std::move(two->aigerBytes));
                metrics.revisionRebuild += elapsed(rebuildTwoStart);
                ++metrics.revisionRebuilds;
            }
            const auto count = child->index.gateCount();
            if (current->index.gateCount() - count != path.gain) {
                log << "status=GainMismatch path=" << path.first->key << '\n';
                continue;
            }
            if (options.backtrackDepth > 0 && (branchStack.empty() || commitsSinceBranchSave >= 15)) {
                std::vector<SavedPath> runners;
                std::set<std::pair<std::string, std::string>> seenRunners;
                seenRunners.emplace(path.first->key, path.second ? path.second->key : std::string{});
                for (std::size_t j = pathIdx + 1; j < paths.size() && runners.size() < 2; ++j) {
                    if (paths[j].gain <= 0) continue;
                    if (paths[j].first->key == path.first->key) continue;
                    const std::string secKey = paths[j].second ? paths[j].second->key : std::string{};
                    if (!seenRunners.emplace(paths[j].first->key, secKey).second) continue;
                    if (triedBacktrackPaths.count({revisionId, paths[j].first->key, secKey}) != 0) continue;
                    runners.push_back({*paths[j].first, paths[j].second, paths[j].gain});
                }
                if (runners.empty() && commitsSinceBranchSave >= 30) {
                    for (const auto& mv : first.moves) {
                        if (runners.size() >= 2) break;
                        if (mv.gain != 0 || mv.addedGates != 0) continue;
                        if (mv.key == path.first->key) continue;
                        if (!seenRunners.emplace(mv.key, std::string{}).second) continue;
                        if (triedBacktrackPaths.count({revisionId, mv.key, std::string{}}) != 0) continue;
                        runners.push_back({mv, std::nullopt, mv.gain});
                    }
                }
                if (!runners.empty()) {
                    if (branchStack.size() >= options.backtrackDepth) branchStack.pop_front();
                    branchStack.push_back(BranchPoint{current->circuit().clone(), revisionId, summary.rounds,
                                                      current->index.gateCount(), std::move(runners), options.seed});
                    commitsSinceBranchSave = 0;
                }
            }
            const auto recordMoveStats = [&]() {
                metrics.zeroGainCommitted += path.first->gain == 0;
                metrics.negGainCommitted += path.first->gain < 0;
                metrics.directRedundancyCommitted += path.first->directRemoval;
                metrics.zeroWrapperCommitted += (path.first->addedGates == 0);
                metrics.sa1Committed += (attachment(path.first->alternative).dominatorStuckAt == analysis::StuckAt::One);
                if (path.second) {
                    metrics.directRedundancyCommitted += path.second->directRemoval;
                    metrics.zeroWrapperCommitted += (path.second->addedGates == 0);
                    metrics.sa1Committed +=
                        (attachment(path.second->alternative).dominatorStuckAt == analysis::StuckAt::One);
                }
            };
            if (options.checkpointEveryCommits == 1) {
                const bool beatCertified = static_cast<std::size_t>(count) < bestCertifiedGates;
                if (beatCertified) {
                    const auto outcome = checkpoint(original, originalAiger, child->circuit(), count, output, checker,
                                                    currentCkptTimeout(), verifyUntil, started, summary, metrics,
                                                    lastCkptStats, log);
                    if (outcome != CheckpointOutcome::Published) {
                        continue;
                    }
                    bestCertifiedGates = static_cast<std::size_t>(count);
                    lastCertifiedCircuit = child->circuit().clone();
                    lastCertifiedCommits = inMemoryCommits + steps;
                    summary.gatesAfter = bestCertifiedGates;
                    summary.commits = inMemoryCommits + steps;
                    summary.status = "CertifiedImprovement";
                }
                trace << formatTraceMove(*path.first, *one, summary.rounds, 1, path.gain, policy,
                                         options.checkpointOnlyCec);
                if (two) {
                    trace << formatTraceMove(*path.second, *two, summary.rounds, 2, path.gain, policy,
                                             options.checkpointOnlyCec);
                }
                trace.flush();
                recordMoveStats();
                const auto updateStart = Clock::now();
                queue.refresh(*current, *child, touched);
                metrics.scheduling += elapsed(updateStart);
                current = std::move(child);
                ++revisionId;
                inMemoryCommits += steps;
                passCommits += steps;
                commitsSinceBranchSave += steps;
                commitsSinceCheckpoint = 0;
                lastCheckpointAt = Clock::now();
                if (static_cast<std::size_t>(count) < bestSeenGates) {
                    if (metrics.backtracks > 0 && beatCertified) {
                        ++metrics.postBacktrackImprovements;
                        if (!currentBacktrackWon) {
                            currentBacktrackWon = true;
                            ++metrics.backtrackWins;
                        }
                    }
                    bestSeenGates = static_cast<std::size_t>(count);
                    lastBestImprovementAt = Clock::now();
                }
                accepted = true;
                break;
            }
            pendingTrace.push_back(
                formatTraceMove(*path.first, *one, summary.rounds, 1, path.gain, policy, options.checkpointOnlyCec));
            if (two) {
                pendingTrace.push_back(formatTraceMove(*path.second, *two, summary.rounds, 2, path.gain, policy,
                                                       options.checkpointOnlyCec));
            }
            recordMoveStats();
            const auto updateStart = Clock::now();
            queue.refresh(*current, *child, touched);
            metrics.scheduling += elapsed(updateStart);
            current = std::move(child);
            ++revisionId;
            inMemoryCommits += steps;
            passCommits += steps;
            commitsSinceBranchSave += steps;
            commitsSinceCheckpoint += steps;
            if (static_cast<std::size_t>(count) < bestSeenGates) {
                if (metrics.backtracks > 0 && static_cast<std::size_t>(count) < bestCertifiedGates) {
                    ++metrics.postBacktrackImprovements;
                    if (!currentBacktrackWon) {
                        currentBacktrackWon = true;
                        ++metrics.backtrackWins;
                    }
                }
                bestSeenGates = static_cast<std::size_t>(count);
                lastBestImprovementAt = Clock::now();
            }
            accepted = true;
            const bool strictlyBetter = static_cast<std::size_t>(count) < bestCertifiedGates;
            const bool countDue = commitsSinceCheckpoint >= options.checkpointEveryCommits;
            const bool intervalDue =
                options.checkpointIntervalSeconds > 0.0 && elapsed(lastCheckpointAt) >= options.checkpointIntervalSeconds;
            const bool capReached = options.maxCommits != 0 && inMemoryCommits >= options.maxCommits;
            if (strictlyBetter && (countDue || intervalDue || capReached)) {
                const auto outcome = publishCurrentCheckpoint();
                if (outcome == CheckpointOutcome::HardFailure) {
                    if (options.checkpointOnlyCec) {
                        rollbackToLastCertified("PeriodicHardFailure");
                    } else {
                        periodicHardFailure = true;
                        log << "status=PeriodicCheckpointHardFailure certified_gates=" << summary.gatesAfter
                            << " uncheckpointed_commits=" << commitsSinceCheckpoint << '\n';
                    }
                } else if (outcome == CheckpointOutcome::TransientFailure) {
                    lastCheckpointAt = Clock::now();
                    log << "status=PeriodicCheckpointRetry certified_gates=" << summary.gatesAfter
                        << " uncheckpointed_commits=" << commitsSinceCheckpoint << '\n';
                }
            }
            break;
        }
        if (accepted) {
            consecutiveEmptyRounds = 0;
            ++consecutiveCommits;
            if (options.adaptiveBatch) {
                currentBatch1 = consecutiveCommits >= 3 ? std::max<std::size_t>(12, options.batch1 / 2) : options.batch1;
            }
        } else {
            consecutiveCommits = 0;
            ++consecutiveEmptyRounds;
            if (options.adaptiveBatch) {
                if (consecutiveEmptyRounds >= 12) {
                    currentBatch1 = std::min<std::size_t>(120, options.batch1 * 4);
                } else if (consecutiveEmptyRounds >= 4) {
                    currentBatch1 = std::min<std::size_t>(120, std::max(currentBatch1, options.batch1 * 2));
                }
            }
        }
        log << "round=" << summary.rounds << " pins=" << first.consumed << '/' << pins.size()
            << " paths=" << paths.size() << " committed=" << accepted << " gates=" << current->index.gateCount()
            << " certified_gates=" << summary.gatesAfter << " elapsed_s=" << elapsed(started) << '\n';
        if (candidates) candidates->flush();
    }
    if (commitsSinceCheckpoint > 0 && !periodicHardFailure &&
        static_cast<std::size_t>(current->index.gateCount()) < bestCertifiedGates) {
        const auto outcome = publishCurrentCheckpoint();
        if (outcome != CheckpointOutcome::Published) {
            log << "status=FinalCheckpointSkipped certified_gates=" << summary.gatesAfter
                << " uncheckpointed_commits=" << commitsSinceCheckpoint << '\n';
        }
    }
    log << "profile queries=" << metrics.queries << " wire_previews=" << metrics.wire << " gate_previews=" << metrics.gate
        << " schedule_s=" << metrics.scheduling << " search_s=" << metrics.search << " preview_s=" << metrics.preview
        << " lookahead_s=" << metrics.lookahead << " revision_rebuild_s=" << metrics.revisionRebuild
        << " revision_rebuilds=" << metrics.revisionRebuilds << " cec_s=" << metrics.cec
        << " move_cec_s=" << metrics.moveCec << " checkpoint_cec_s=" << metrics.checkpointCec
        << " aiger_write_s=" << metrics.aigerWrite << " abc_run_s=" << metrics.abcRun
        << " serialize_s=" << metrics.serialize << " checkpoint_s=" << metrics.checkpoint
        << " projection_s=" << metrics.projection << " setup_s=" << metrics.setup
        << " projection_builds=" << metrics.projectionBuilds << " projection_cache_hits=" << metrics.projectionCacheHits
        << " single_affected_nary=" << metrics.singleAffectedNary
        << " single_affected_unary=" << metrics.singleAffectedUnary
        << " multi_affected_gates=" << metrics.multiAffectedGates
        << " multi_affected_xor=" << metrics.multiAffectedXor
        << " projection_skipped=" << metrics.projectionSkipped
        << " shallow_s=" << metrics.shallow << " deep_s=" << metrics.tiers[0].deepSeconds + metrics.tiers[1].deepSeconds
        << " shallow_trials=" << metrics.shallowTrials << " deep_trials=" << metrics.deepTrials
        << " shallow_cutoffs=" << metrics.shallowCutoffs << " promoted_roots=" << metrics.deepRoots
        << " opportunities=" << metrics.tiers[0].opportunities + metrics.tiers[1].opportunities
        << " promoted=" << metrics.tiers[0].promoted + metrics.tiers[1].promoted
        << " improved=" << metrics.tiers[0].improved + metrics.tiers[1].improved
        << " zero_gain_reserved=" << metrics.zeroGainReserved << " zero_gain_committed=" << metrics.zeroGainCommitted
        << " zero_gain_positive_paths=" << metrics.zeroGainPositivePaths
        << " neg_gain_explored=" << metrics.negGainExplored << " neg_gain_committed=" << metrics.negGainCommitted
        << " neg_gain_positive_paths=" << metrics.negGainPositivePaths
        << " direct_red_found=" << metrics.directRedundancyFound
        << " direct_red_committed=" << metrics.directRedundancyCommitted
        << " zero_wrapper_committed=" << metrics.zeroWrapperCommitted
        << " sa1_committed=" << metrics.sa1Committed
        << " backtracks=" << metrics.backtracks << " backtrack_wins=" << metrics.backtrackWins
        << " post_backtrack_improvements=" << metrics.postBacktrackImprovements
        << " checkpoint_only_cec=" << (options.checkpointOnlyCec ? 1 : 0)
        << " checkpoint_rollbacks=" << metrics.checkpointRollbacks
        << " lookahead_children=" << metrics.lookaheadChildren
        << " lookahead_truncated=" << metrics.lookaheadTruncated
        << " passes=" << passNumber
        << " uncheckpointed_commits=" << commitsSinceCheckpoint
        << " elapsed_s=" << elapsed(started) << '\n';
    return summary;
}

}  // namespace

OptimizeSummary optimizeCircuit(aig::Circuit circuit, const OptimizeOptions& options, std::ostream& log,
                                const std::string& outputPath) {
    return optimize(std::move(circuit), options, log, outputPath, Clock::now());
}

int runOptimizeCommand(int argc, char** argv) {
    OptimizeOptions options;
    std::string input;
    std::string output = "optimized.bench";
    for (int index = 2; index < argc; ++index) {
        const std::string flag = argv[index];
        const auto need = [&] {
            if (index + 1 >= argc) throw std::invalid_argument("missing value for " + flag);
            return std::string(argv[++index]);
        };
        if (flag == "--input") input = need();
        else if (flag == "--output") output = need();
        else if (flag == "--alternatives") {
            const auto value = need();
            if (value == "wire") options.alternatives = OptimizeOptions::Alternatives::Wire;
            else if (value == "gate") options.alternatives = OptimizeOptions::Alternatives::Gate;
            else if (value == "both") options.alternatives = OptimizeOptions::Alternatives::Both;
            else throw std::invalid_argument("alternatives must be wire, gate, or both");
        } else if (flag == "--policy") {
            const auto value = need();
            if (value == "greedy") options.policy = OptimizeOptions::Policy::Greedy;
            else if (value == "lookahead2") options.policy = OptimizeOptions::Policy::Lookahead2;
            else throw std::invalid_argument("policy must be greedy or lookahead2");
        } else if (flag == "--gate-search") {
            const auto value = need();
            if (value == "full") options.gateSearch = OptimizeOptions::GateSearch::Full;
            else if (value == "tiered") options.gateSearch = OptimizeOptions::GateSearch::Tiered;
            else if (value == "shallow-only") options.gateSearch = OptimizeOptions::GateSearch::ShallowOnly;
            else throw std::invalid_argument("gate search must be full, tiered, or shallow-only");
        } else if (flag == "--rank-alternatives") {
            options.rankAlternatives = true;
        } else if (flag == "--no-projection-cache") options.cacheDominatorProjections = false;
        else if (flag == "--no-zero-lookahead") options.reserveZeroGainLookahead = false;
        else if (flag == "--adaptive-zero-lookahead") options.adaptiveZeroGainLookahead = true;
        else if (flag == "--causal-zero-lookahead") options.causalZeroLookahead = true;
        else if (flag == "--negative-lookahead-floor") options.negativeLookaheadFloor = std::stoi(need());
        else if (flag == "--direct-redundancy") options.directRedundancy = true;
        else if (flag == "--absorb-dominator") options.absorbDominator = true;
        else if (flag == "--dual-dominator-polarity") options.dualDominatorPolarity = true;
        else if (flag == "--adaptive-batch") options.adaptiveBatch = true;
        else if (flag == "--structural-tie-break") options.structuralTieBreak = true;
        else if (flag == "--late-deep-search") options.lateDeepSearch = true;
        else if (flag == "--backtrack-depth") options.backtrackDepth = std::stoull(need());
        else if (flag == "--backtrack-stall-rounds") options.backtrackStallRounds = std::stoull(need());
        else if (flag == "--max-backtracks") options.maxBacktracks = std::stoull(need());
        else if (flag == "--stall-seconds") options.stallSeconds = std::stod(need());
        else if (flag == "--equal-lookahead-share") options.equalLookaheadShare = true;
        else if (flag == "--round-budget-seconds") options.roundBudgetSeconds = std::stod(need());
        else if (flag == "--limit-seconds") options.limitSeconds = std::stod(need());
        else if (flag == "--batch1") options.batch1 = std::stoull(need());
        else if (flag == "--max-commits" || flag == "--defer-rounds") options.maxCommits = std::stoull(need());
        else if (flag == "--checkpoint-every") options.checkpointEveryCommits = std::stoull(need());
        else if (flag == "--checkpoint-interval-seconds") options.checkpointIntervalSeconds = std::stod(need());
        else if (flag == "--checkpoint-only-cec") options.checkpointOnlyCec = true;
        else if (flag == "--step-cec") options.checkpointOnlyCec = false;
        else if (flag == "--multi-pass") options.multiPass = true;
        else if (flag == "--compact-logs") options.compactLogs = true;
        else if (flag == "--batch2") options.batch2 = std::stoull(need());
        else if (flag == "--width") options.width = std::stoull(need());
        else if (flag == "--cec-shortlist") options.cecShortlist = std::stoull(need());
        else if (flag == "--seed") options.seed = static_cast<std::uint32_t>(std::stoul(need()));
        else throw std::invalid_argument("unknown option " + flag);
    }
    if (input.empty()) throw std::invalid_argument("rar_optimize requires --input");
    if (std::filesystem::exists(output) && std::filesystem::equivalent(input, output)) {
        throw std::invalid_argument("optimizer output must differ from its input BENCH");
    }
    const auto started = Clock::now();
    auto circuit = aig::BenchParser::parseFile(input);
    const auto summary = optimize(std::move(circuit), options, std::cerr, output, started);
    std::cout << "rar_optimize status=" << summary.status << " gates_before=" << summary.gatesBefore
              << " gates_after=" << summary.gatesAfter << " commits=" << summary.commits
              << " rounds=" << summary.rounds << " cec_pairs=" << summary.cecCalls << '\n';
    return summary.status == "NoCertifiedResult" ? 1 : 0;
}

}  // namespace satrar::rar
