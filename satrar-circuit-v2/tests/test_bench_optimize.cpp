#include "satrar/aig/BenchParser.hpp"
#include "satrar/aig/BenchWriter.hpp"
#include "satrar/rar/EquivalenceChecker.hpp"
#include "satrar/rar/NativeRewrite.hpp"
#include "satrar/rar/Optimizer.hpp"
#include "satrar/rar/Rewriter.hpp"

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

    // Stage 7A.1: sa1 constant shortcut identity is Literal(1) (OR(dom, ~1) = dom), not Literal(0) (OR(dom, ~0) = 1).
    {
        const auto c = satrar::aig::BenchParser::parse("INPUT(a)\nINPUT(b)\nOUTPUT(y)\ny = NAND(a, b)\n");
        satrar::aig::NodeId yId = satrar::aig::kInvalidNodeId;
        for (satrar::aig::NodeId id = 0; id < c.nodes().size(); ++id) {
            if (c.nodes()[id].symbol == "y") yId = id;
        }
        const satrar::analysis::PinFault dummyFault{{yId, 0}, satrar::analysis::StuckAt::One};
        const satrar::rar::WireAlternative idAlt{{dummyFault, yId, "noop", satrar::analysis::StuckAt::One},
                                                 satrar::aig::Literal(1)};
        const satrar::rar::WireAlternative oneAlt{{dummyFault, yId, "const1", satrar::analysis::StuckAt::One},
                                                  satrar::aig::Literal(0)};
        const satrar::rar::NativeRewriteIndex idx(c);
        satrar::rar::NativeRewrite pId(idx);
        pId.add(idAlt, true);
        const auto mId = pId.materialize();
        CHECK(mId.evaluate({true, true})[0] == false);
        CHECK(mId.evaluate({true, false})[0] == true);
        const auto rId = satrar::rar::Rewriter::addAlternative(c, idAlt);
        CHECK(rId.evaluate({true, true})[0] == false);
        CHECK(rId.evaluate({true, false})[0] == true);

        satrar::rar::NativeRewrite pOne(idx);
        pOne.add(oneAlt, true);
        const auto mOne = pOne.materialize();
        CHECK(mOne.evaluate({true, true})[0] == true);
        CHECK(mOne.evaluate({false, false})[0] == true);
        const auto rOne = satrar::rar::Rewriter::addAlternative(c, oneAlt);
        CHECK(rOne.evaluate({true, true})[0] == true);
        CHECK(rOne.evaluate({false, false})[0] == true);
    }

    // Stage 7A.3: n-ary Boolean folding (duplicate & complementary fanins for AND/NAND/OR/NOR/XOR/XNOR).
    {
        const auto testAbsorbComplement = [&](const char* bench, satrar::analysis::StuckAt domPol, bool invertA,
                                              bool expectedConstVal) -> int {
            const auto c = satrar::aig::BenchParser::parse(bench);
            satrar::aig::NodeId gId = satrar::aig::kInvalidNodeId;
            satrar::aig::NodeId aId = satrar::aig::kInvalidNodeId;
            for (satrar::aig::NodeId id = 0; id < c.nodes().size(); ++id) {
                if (c.nodes()[id].symbol == "g") gId = id;
                if (c.nodes()[id].symbol == "a") aId = id;
            }
            const auto aLit = satrar::aig::Literal::fromVariable(c.nodes()[aId].aagVar);
            const auto srcLit = invertA ? ~aLit : aLit;
            const auto nonCtrl = (domPol == satrar::analysis::StuckAt::One)
                                     ? (invertA ? satrar::analysis::StuckAt::One : satrar::analysis::StuckAt::Zero)
                                     : (invertA ? satrar::analysis::StuckAt::One : satrar::analysis::StuckAt::Zero);
            const satrar::analysis::PinFault dummyFault{{gId, 2}, nonCtrl};
            const satrar::rar::WireAlternative alt{{dummyFault, gId, "comp", domPol}, srcLit};
            const satrar::rar::NativeRewriteIndex idx(c);
            satrar::rar::NativeRewrite p(idx);
            p.add(alt, true);
            p.remove(dummyFault);
            const auto out = p.materialize();
            // Original circuit has 2 gates (g + y); after g collapses to constant and folds into y, only 1 alias gate remains (0 logic nodes).
            CHECK(out.stats().logicGates == 0);
            CHECK(p.gateCount() == 1);
            CHECK(int(satrar::aig::BenchWriter::gateCount(out)) == 1);
            for (unsigned mask = 0; mask < 16; ++mask) {
                const bool a = (mask & 1u) != 0, b = (mask & 2u) != 0, cv = (mask & 4u) != 0, d = (mask & 8u) != 0;
                const bool expected = expectedConstVal ? d : d;
                CHECK(out.evaluate({a, b, cv, d})[0] == expected);
            }
            return 0;
        };
        // NAND(a, b, c) + sa1 ~a -> const 1 -> AND(1, d) = d (0 logic gates)
        CHECK(testAbsorbComplement("INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\ng = NAND(a, b, c)\ny = AND(g, d)\n",
                                   satrar::analysis::StuckAt::One, true, true) == 0);
        // AND(a, b, c) + sa0 ~a -> const 0 -> OR(0, d) = d (0 logic gates)
        CHECK(testAbsorbComplement("INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\ng = AND(a, b, c)\ny = OR(g, d)\n",
                                   satrar::analysis::StuckAt::Zero, true, false) == 0);
        // OR(a, b, c) + sa1 a -> const 1 -> AND(1, d) = d (0 logic gates)
        CHECK(testAbsorbComplement("INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\ng = OR(a, b, c)\ny = AND(g, d)\n",
                                   satrar::analysis::StuckAt::One, false, true) == 0);
        // NOR(a, b, c) + sa0 a -> const 0 -> OR(0, d) = d (0 logic gates)
        CHECK(testAbsorbComplement("INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\ng = NOR(a, b, c)\ny = OR(g, d)\n",
                                   satrar::analysis::StuckAt::Zero, false, false) == 0);
        // Duplicate dedup: NAND(a, b, c, d) + sa1 a + remove pin 3=1 -> NAND(a, b, c, a) -> NAND(a, b, c) (3 inputs)
        {
            const auto c = satrar::aig::BenchParser::parse(
                "INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\ny = NAND(a, b, c, d)\n");
            satrar::aig::NodeId yId = satrar::aig::kInvalidNodeId;
            satrar::aig::NodeId aId = satrar::aig::kInvalidNodeId;
            for (satrar::aig::NodeId id = 0; id < c.nodes().size(); ++id) {
                if (c.nodes()[id].symbol == "y") yId = id;
                if (c.nodes()[id].symbol == "a") aId = id;
            }
            const auto aLit = satrar::aig::Literal::fromVariable(c.nodes()[aId].aagVar);
            const satrar::analysis::PinFault dummyFault{{yId, 3}, satrar::analysis::StuckAt::One};
            const satrar::rar::WireAlternative alt{{dummyFault, yId, "dup", satrar::analysis::StuckAt::One}, aLit};
            const satrar::rar::NativeRewriteIndex idx(c);
            satrar::rar::NativeRewrite p(idx);
            p.add(alt, true);
            p.remove(dummyFault);
            const auto out = p.materialize();
            CHECK(p.gateCount() == 1);
            for (const auto& node : out.nodes()) {
                if (node.isLogic()) CHECK(node.inputLiterals().size() == 3);
            }
        }
        // XOR(a, b, a, c) with pin 3=1 -> XOR(a, b, a, 1) -> ~b (1 gate)
        {
            const auto c = satrar::aig::BenchParser::parse(
                "INPUT(a)\nINPUT(b)\nINPUT(c)\nOUTPUT(y)\ny = XOR(a, b, a, c)\n");
            satrar::aig::NodeId yId = satrar::aig::kInvalidNodeId;
            for (satrar::aig::NodeId id = 0; id < c.nodes().size(); ++id) {
                if (c.nodes()[id].symbol == "y") yId = id;
            }
            const satrar::rar::NativeRewriteIndex idx(c);
            satrar::rar::NativeRewrite p(idx);
            p.remove({{yId, 3}, satrar::analysis::StuckAt::One});
            const auto out = p.materialize();
            CHECK(out.stats().logicGates == 0);
            CHECK(int(satrar::aig::BenchWriter::gateCount(out)) == p.gateCount());
            for (unsigned mask = 0; mask < 8; ++mask) {
                const bool a = (mask & 1u) != 0, b = (mask & 2u) != 0, cv = (mask & 4u) != 0;
                CHECK(out.evaluate({a, b, cv})[0] == !b);
            }
        }
    }

    // Stage 7A.4: sa0 NOR/NOT multi-literal gate absorption directly emits AND(cube) with no extra NOT inverter.
    {
        const auto c = satrar::aig::BenchParser::parse(
            "INPUT(a)\nINPUT(b)\nINPUT(x1)\nINPUT(x2)\nOUTPUT(y)\n"
            "y = NOR(a, b)\n");
        const auto findSym = [&](const std::string& sym) {
            for (satrar::aig::NodeId id = 0; id < c.nodes().size(); ++id) {
                if (c.nodes()[id].symbol == sym) return id;
            }
            return satrar::aig::kInvalidNodeId;
        };
        const auto yId = findSym("y");
        const auto x1 = satrar::aig::Literal::fromVariable(c.nodes()[findSym("x1")].aagVar);
        const auto x2 = satrar::aig::Literal::fromVariable(c.nodes()[findSym("x2")].aagVar);
        const satrar::rar::GateAlternative gateAlt{
            {{{yId, 0}, satrar::analysis::StuckAt::Zero}, yId, "nor_abs", satrar::analysis::StuckAt::Zero},
            {x1, x2},
            {}};
        const satrar::rar::NativeRewriteIndex idx(c);
        satrar::rar::NativeRewrite p(idx);
        p.add(gateAlt, true);
        const auto out = p.materialize();
        // Original NOR (1) + AND(x1, x2) (1) = 2 gates total (no extra inv_* inverter!).
        CHECK(p.gateCount() == 2);
        CHECK(int(satrar::aig::BenchWriter::gateCount(out)) == 2);
        for (unsigned mask = 0; mask < 16; ++mask) {
            const bool a = (mask & 1u) != 0, b = (mask & 2u) != 0, v1 = (mask & 4u) != 0, v2 = (mask & 8u) != 0;
            const bool expected = (!(a || b)) && (!(v1 && v2));
            CHECK(out.evaluate({a, b, v1, v2})[0] == expected);
        }
    }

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
    options.checkpointOnlyCec = false;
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
    CHECK(checkpointLines >= 2);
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
    CHECK(stage6Text.find("checkpoint_only_cec=1") != std::string::npos);
    CHECK(stage6Text.find("checkpoint_rollbacks=0") != std::string::npos);
    CHECK(stage6Text.find("addition=equivalent") == std::string::npos);
    CHECK(stage6Text.find("zero_wrapper_committed=") != std::string::npos);
    CHECK(stage6Text.find("sa1_committed=") != std::string::npos);
    CHECK(stage6Text.find("backtracks=") != std::string::npos);
    std::size_t stage6Checkpoints = 0;
    for (std::size_t pos = 0; (pos = stage6Text.find("checkpoint gate_count=", pos)) != std::string::npos; pos += 22) {
        ++stage6Checkpoints;
    }
    CHECK(stage6Checkpoints >= 2);
    CHECK(stage6.cecCalls == stage6Checkpoints);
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
