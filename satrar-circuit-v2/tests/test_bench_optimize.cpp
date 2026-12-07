#include "satrar/aig/BenchParser.hpp"
#include "satrar/aig/BenchWriter.hpp"
#include "satrar/rar/EquivalenceChecker.hpp"
#include "satrar/rar/NativeRewrite.hpp"
#include "satrar/rar/Optimizer.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #cond);            \
            return 1;                                                                        \
        }                                                                                    \
    } while (0)

int main() {
    const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
    const auto b01 = satrar::aig::BenchParser::parseFile((root / "satrar-cpp/benchmarks/inputs/itc99/b01.bench").string());
    const auto text = satrar::aig::BenchWriter::write(b01);
    const auto again = satrar::aig::BenchParser::parse(text);
    CHECK(again.stats().gateCount() == b01.stats().gateCount());
    CHECK(again.stats().flipFlops == b01.stats().flipFlops);
    CHECK(again.benchBoundary().outputs.size() == b01.benchBoundary().outputs.size());
    CHECK(again.benchBoundary().inputs.size() == b01.benchBoundary().inputs.size());
    CHECK(satrar::aig::BenchWriter::gateCount(b01) == b01.stats().gateCount());

    const char* duplicate = "INPUT(a)\nINPUT(b)\nOUTPUT(y)\nOUTPUT(y)\nn = AND(a, b)\ny = NOT(n)\n";
    const auto shared = satrar::aig::BenchParser::parse(duplicate);
    CHECK(shared.benchBoundary().outputs.size() == 2);
    CHECK(shared.primaryOutputs().size() == 1);
    const auto sharedAgain = satrar::aig::BenchParser::parse(satrar::aig::BenchWriter::write(shared));
    CHECK(sharedAgain.benchBoundary().outputs.size() == 2);
    CHECK(sharedAgain.stats().gateCount() == shared.stats().gateCount());

    const satrar::rar::EquivalenceChecker checker;
    if (!checker.available()) {
        std::fprintf(stderr, "test_bench_optimize: skip CEC, ABC unavailable\n");
        return 77;
    }
    const auto same = checker.check(b01, again, 30);
    CHECK(same.verdict == satrar::rar::EquivalenceVerdict::Equivalent);

    const char* native =
        "INPUT(a)\nINPUT(b)\nOUTPUT(y)\n"
        "nb = NOT(b)\nn = AND(a,b)\nm = AND(a,nb)\ny = OR(n,m)\n"
        "dead = XOR(a,b)\n";
    const auto mixed = satrar::aig::BenchParser::parse(native);
    const auto find = [&](const std::string& name) {
        for (satrar::aig::NodeId id = 0; id < mixed.nodes().size(); ++id) {
            if (mixed.nodes()[id].symbol == name) return id;
        }
        return satrar::aig::kInvalidNodeId;
    };
    const auto y = find("y");
    const satrar::analysis::PinFault fault{{y, 0}, satrar::analysis::StuckAt::One};
    const satrar::rar::WireAlternative alternative{{fault, y, "fixture"}, satrar::aig::Literal::fromVariable(
        mixed.nodes()[find("a")].aagVar)};
    const satrar::rar::NativeRewriteIndex index(mixed);
    satrar::rar::NativeRewrite patch(index);
    patch.add(alternative);
    const auto withAddition = patch.materialize();
    const auto addedReloaded = satrar::aig::BenchParser::parse(satrar::aig::BenchWriter::write(withAddition));
    CHECK(int(addedReloaded.stats().gateCount()) == patch.gateCount());
    CHECK(checker.check(mixed, withAddition, 10).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    CHECK(checker.check(withAddition, addedReloaded, 10).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    patch.remove(fault);
    const auto withRemoval = patch.materialize();
    const auto reloaded = satrar::aig::BenchParser::parse(satrar::aig::BenchWriter::write(withRemoval));
    CHECK(int(reloaded.stats().gateCount()) == patch.gateCount());
    CHECK(patch.gateCount() == 2);
    CHECK(checker.check(withAddition, reloaded, 10).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    bool keptDeadXor = false;
    for (const auto& node : reloaded.nodes()) {
        if (node.symbol == "dead" && node.isLogic() && node.gateKind() == satrar::aig::GateKind::Xor) keptDeadXor = true;
    }
    CHECK(keptDeadXor);

    const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto destination = std::filesystem::temp_directory_path() / ("satrar-v2-b01-opt-" + unique + ".bench");
    satrar::rar::OptimizeOptions options;
    options.limitSeconds = 60;
    options.batch1 = 4;
    options.maxCommits = 2;
    options.batch2 = 2;
    options.width = 2;
    options.cecShortlist = 2;
    options.maxTrials = 200;
    options.policy = satrar::rar::OptimizeOptions::Policy::Greedy;
    std::ostringstream log;
    const auto summary = satrar::rar::optimizeCircuit(b01.clone(), options, log, destination.string());
    const auto logged = log.str();
    std::cerr << logged;
    CHECK(summary.status != "NoCertifiedResult");
    CHECK(summary.gatesAfter <= summary.gatesBefore);
    CHECK(summary.commits <= options.maxCommits);
    CHECK(summary.cecCalls >= 1);
    CHECK(logged.find("checkpoint gate_count=") != std::string::npos);
    if (summary.commits != 0) {
        CHECK(logged.find("addition=equivalent removal=equivalent") != std::string::npos);
        CHECK(summary.cecCalls >= 4);
    }
    const auto optimized = satrar::aig::BenchParser::parseFile(destination.string());
    const auto verified = checker.check(b01, optimized, 30);
    CHECK(verified.verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    CHECK(satrar::aig::BenchWriter::gateCount(optimized) == summary.gatesAfter);

    options.policy = satrar::rar::OptimizeOptions::Policy::Lookahead2;
    options.alternatives = satrar::rar::OptimizeOptions::Alternatives::Both;
    options.gateSearch = satrar::rar::OptimizeOptions::GateSearch::ShallowOnly;
    options.batch2 = 24;
    options.width = 1;
    options.cecShortlist = 4;
    options.maxTrials = 2000;
    std::ostringstream lookaheadLog;
    const auto lookahead = satrar::rar::optimizeCircuit(b01.clone(), options, lookaheadLog, destination.string());
    CHECK(lookahead.status == "CertifiedImprovement");
    CHECK(lookahead.commits == 2);
    CHECK(lookahead.gatesBefore == lookahead.gatesAfter + 4);
    CHECK(lookahead.cecCalls >= 6);
    CHECK(lookaheadLog.str().find("zero_gain_committed=1") != std::string::npos);
    const auto afterZeroGain = satrar::aig::BenchParser::parseFile(destination.string());
    CHECK(checker.check(b01, afterZeroGain, 30).verdict == satrar::rar::EquivalenceVerdict::Equivalent);

    satrar::rar::OptimizeOptions periodicOpts;
    periodicOpts.limitSeconds = 60;
    periodicOpts.alternatives = satrar::rar::OptimizeOptions::Alternatives::Both;
    periodicOpts.policy = satrar::rar::OptimizeOptions::Policy::Lookahead2;
    periodicOpts.gateSearch = satrar::rar::OptimizeOptions::GateSearch::Tiered;
    periodicOpts.rankAlternatives = true;
    periodicOpts.batch1 = 30;
    periodicOpts.batch2 = 16;
    periodicOpts.width = 3;
    periodicOpts.cecShortlist = 4;
    periodicOpts.maxCommits = 6;
    periodicOpts.checkpointEveryCommits = 3;
    std::ostringstream periodicLog;
    const auto periodic = satrar::rar::optimizeCircuit(b01.clone(), periodicOpts, periodicLog, destination.string());
    const auto periodicText = periodicLog.str();
    CHECK(periodic.status == "CertifiedImprovement");
    CHECK(periodic.commits >= 4);
    CHECK(periodic.gatesAfter < periodic.gatesBefore);
    std::size_t checkpointLines = 0;
    for (std::size_t pos = 0; (pos = periodicText.find("checkpoint gate_count=", pos)) != std::string::npos; pos += 22) {
        ++checkpointLines;
    }
    CHECK(checkpointLines == 2);
    CHECK(periodicText.find("uncheckpointed_commits=0") != std::string::npos);
    const auto afterPeriodic = satrar::aig::BenchParser::parseFile(destination.string());
    CHECK(satrar::aig::BenchWriter::gateCount(afterPeriodic) == periodic.gatesAfter);
    CHECK(checker.check(b01, afterPeriodic, 30).verdict == satrar::rar::EquivalenceVerdict::Equivalent);

    periodicOpts.checkpointEveryCommits = 10;
    std::ostringstream finalOnlyLog;
    const auto finalOnly = satrar::rar::optimizeCircuit(b01.clone(), periodicOpts, finalOnlyLog, destination.string());
    const auto finalOnlyText = finalOnlyLog.str();
    CHECK(finalOnly.status == "CertifiedImprovement");
    CHECK(finalOnly.commits == periodic.commits);
    CHECK(finalOnly.gatesAfter == periodic.gatesAfter);
    std::size_t finalOnlyCheckpoints = 0;
    for (std::size_t pos = 0; (pos = finalOnlyText.find("checkpoint gate_count=", pos)) != std::string::npos; pos += 22) {
        ++finalOnlyCheckpoints;
    }
    CHECK(finalOnlyCheckpoints == 2);
    CHECK(finalOnlyText.find("uncheckpointed_commits=0") != std::string::npos);
    const auto afterFinalOnly = satrar::aig::BenchParser::parseFile(destination.string());
    CHECK(satrar::aig::BenchWriter::gateCount(afterFinalOnly) == finalOnly.gatesAfter);
    CHECK(satrar::aig::BenchParser::parse(satrar::aig::BenchWriter::write(afterFinalOnly)).stats().gateCount() ==
          finalOnly.gatesAfter);
    CHECK(checker.check(b01, afterFinalOnly, 30).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    {
        std::ifstream roundsFile(destination.string() + ".rounds.tsv");
        std::size_t rows = 0;
        std::string line;
        while (std::getline(roundsFile, line)) {
            if (!line.empty()) ++rows;
        }
        CHECK(rows == 1 + finalOnly.commits);
    }

    const auto compactDest = std::filesystem::temp_directory_path() / ("satrar-v2-b01-compact-" + unique + ".bench");
    periodicOpts.multiPass = true;
    periodicOpts.compactLogs = true;
    periodicOpts.width = 1;
    periodicOpts.maxCommits = 0;
    std::ostringstream multiLog;
    const auto multi = satrar::rar::optimizeCircuit(b01.clone(), periodicOpts, multiLog, compactDest.string());
    CHECK(multi.status == "CertifiedImprovement");
    CHECK(multi.gatesAfter < multi.gatesBefore);
    CHECK(!std::filesystem::exists(compactDest.string() + ".candidates.tsv"));
    CHECK(!std::filesystem::exists(compactDest.string() + ".tiers.tsv"));
    CHECK(multiLog.str().find("aiger_write_s=") != std::string::npos);
    CHECK(multiLog.str().find("abc_run_s=") != std::string::npos);
    const auto afterMulti = satrar::aig::BenchParser::parseFile(compactDest.string());
    CHECK(satrar::aig::BenchWriter::gateCount(afterMulti) == multi.gatesAfter);
    CHECK(checker.check(b01, afterMulti, 30).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    std::filesystem::remove(compactDest);
    std::filesystem::remove(compactDest.string() + ".rounds.tsv");
    std::filesystem::remove(compactDest.string() + ".lookahead.tsv");

    const auto negDest = std::filesystem::temp_directory_path() / ("satrar-v2-b01-neg-" + unique + ".bench");
    periodicOpts.negativeLookaheadFloor = -2;
    periodicOpts.causalZeroLookahead = true;
    std::ostringstream negLog;
    const auto neg = satrar::rar::optimizeCircuit(b01.clone(), periodicOpts, negLog, negDest.string());
    CHECK(neg.status == "CertifiedImprovement");
    CHECK(neg.gatesAfter < neg.gatesBefore);
    CHECK(negLog.str().find("neg_gain_explored=") != std::string::npos);
    const auto afterNeg = satrar::aig::BenchParser::parseFile(negDest.string());
    CHECK(satrar::aig::BenchWriter::gateCount(afterNeg) == neg.gatesAfter);
    CHECK(checker.check(b01, afterNeg, 30).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    std::filesystem::remove(negDest);
    std::filesystem::remove(negDest.string() + ".rounds.tsv");
    std::filesystem::remove(negDest.string() + ".lookahead.tsv");

    const auto stage6Dest = std::filesystem::temp_directory_path() / ("satrar-v2-b01-stage6-" + unique + ".bench");
    satrar::rar::OptimizeOptions stage6Opts;
    stage6Opts.limitSeconds = 30;
    stage6Opts.alternatives = satrar::rar::OptimizeOptions::Alternatives::Both;
    stage6Opts.policy = satrar::rar::OptimizeOptions::Policy::Lookahead2;
    stage6Opts.gateSearch = satrar::rar::OptimizeOptions::GateSearch::Tiered;
    stage6Opts.rankAlternatives = true;
    stage6Opts.adaptiveZeroGainLookahead = true;
    stage6Opts.negativeLookaheadFloor = -1;
    stage6Opts.directRedundancy = true;
    stage6Opts.absorbDominator = true;
    stage6Opts.dualDominatorPolarity = true;
    stage6Opts.adaptiveBatch = true;
    stage6Opts.structuralTieBreak = true;
    stage6Opts.lateDeepSearch = true;
    stage6Opts.backtrackDepth = 3;
    stage6Opts.backtrackStallRounds = 4;
    stage6Opts.maxBacktracks = 3;
    stage6Opts.stallSeconds = 20.0;
    stage6Opts.batch1 = 16;
    stage6Opts.batch2 = 16;
    stage6Opts.width = 1;
    stage6Opts.cecShortlist = 4;
    stage6Opts.checkpointEveryCommits = 10;
    stage6Opts.multiPass = true;
    stage6Opts.compactLogs = true;
    std::ostringstream stage6Log;
    const auto stage6 = satrar::rar::optimizeCircuit(b01.clone(), stage6Opts, stage6Log, stage6Dest.string());
    const auto stage6Text = stage6Log.str();
    CHECK(stage6.status == "CertifiedImprovement");
    CHECK(stage6.gatesAfter < stage6.gatesBefore);
    CHECK(stage6Text.find("zero_wrapper_committed=") != std::string::npos);
    CHECK(stage6Text.find("sa1_committed=") != std::string::npos);
    CHECK(stage6Text.find("backtracks=") != std::string::npos);
    const auto afterStage6 = satrar::aig::BenchParser::parseFile(stage6Dest.string());
    CHECK(satrar::aig::BenchWriter::gateCount(afterStage6) == stage6.gatesAfter);
    CHECK(checker.check(b01, afterStage6, 30).verdict == satrar::rar::EquivalenceVerdict::Equivalent);
    std::filesystem::remove(stage6Dest);
    std::filesystem::remove(stage6Dest.string() + ".rounds.tsv");
    std::filesystem::remove(stage6Dest.string() + ".lookahead.tsv");

    std::filesystem::remove(destination);
    std::filesystem::remove(destination.string() + ".rounds.tsv");
    std::filesystem::remove(destination.string() + ".candidates.tsv");
    std::filesystem::remove(destination.string() + ".tiers.tsv");
    std::filesystem::remove(destination.string() + ".lookahead.tsv");
    std::fprintf(stderr, "test_bench_optimize: ok gates=%zu -> %zu commits=%zu rounds=%zu cec_pairs=%zu\n",
                 summary.gatesBefore, summary.gatesAfter, summary.commits, summary.rounds, summary.cecCalls);
    return 0;
}
