#include "satrar/aig/AagParser.hpp"
#include "satrar/aig/AagWriter.hpp"
#include "satrar/analysis/CircuitSim.hpp"
#include "satrar/analysis/FaultContext.hpp"
#include "satrar/rar/AigRewrite.hpp"
#include "satrar/rar/Optimizer.hpp"
#include "satrar/rar/SatRarEngine.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #cond);        \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

namespace {

using namespace satrar;

bool truthTableEqual(const aig::Circuit& a, const aig::Circuit& b) {
    const std::size_t n = a.primaryInputIds().size();
    if (n != b.primaryInputIds().size() || a.primaryOutputs().size() != b.primaryOutputs().size()) {
        return false;
    }
    const std::size_t total = std::size_t{1} << n;
    std::vector<bool> bits(n, false);
    for (std::size_t mask = 0; mask < total; ++mask) {
        for (std::size_t i = 0; i < n; ++i) {
            bits[i] = ((mask >> i) & 1u) != 0u;
        }
        if (a.evaluate(bits) != b.evaluate(bits)) {
            return false;
        }
    }
    return true;
}

int testSequentialAagRoundtrip() {
    // 2 PIs (2, 4), 3 Latches (6 init 0, 8 init 1, 10 init Q=10), 2 POs, 3 ANDs (12, 14, 16).
    const std::string aag =
        "aag 8 2 3 2 3\n"
        "2\n"
        "4\n"
        "6 12\n"
        "8 15 1\n"
        "10 16 10\n"
        "12\n"
        "17\n"
        "12 2 6\n"
        "14 4 8\n"
        "16 12 14\n"
        "i0 clk_en\n"
        "i1 data_in\n"
        "l0 reg_zero\n"
        "l1 reg_one\n"
        "l2 reg_undef\n"
        "o0 out0\n"
        "o1 out1\n"
        "c\n"
        "sequential test\n";

    const auto c1 = aig::AagParser::parseString(aag, "seq.aag");
    CHECK(c1.aigerBoundary().active);
    CHECK(c1.aigerBoundary().numPrimaryInputs == 2);
    CHECK(c1.aigerBoundary().numPrimaryOutputs == 2);
    CHECK(c1.aigerBoundary().latches.size() == 3);
    CHECK(c1.stats().primaryInputs == 5);   // 2 true PIs + 3 latch Q pseudo-PIs
    CHECK(c1.stats().primaryOutputs == 5);  // 2 true POs + 3 latch D pseudo-POs
    CHECK(c1.stats().flipFlops == 3);
    CHECK(c1.stats().andGates == 3);
    CHECK(c1.aigerBoundary().latches[0].init == aig::AigerLatchInit::Zero);
    CHECK(c1.aigerBoundary().latches[1].init == aig::AigerLatchInit::One);
    CHECK(c1.aigerBoundary().latches[2].init == aig::AigerLatchInit::Undefined);
    CHECK(c1.aigerBoundary().latches[1].symbol.value_or("") == "reg_one");

    const std::string written = aig::AagWriter::writeString(c1);
    const auto c2 = aig::AagParser::parseString(written, "seq_rt.aag");
    CHECK(c2.stats().andGates == 3);
    CHECK(c2.aigerBoundary().latches.size() == 3);
    CHECK(c2.aigerBoundary().latches[0].init == aig::AigerLatchInit::Zero);
    CHECK(c2.aigerBoundary().latches[1].init == aig::AigerLatchInit::One);
    CHECK(c2.aigerBoundary().latches[2].init == aig::AigerLatchInit::Undefined);
    CHECK(c2.aigerBoundary().latches[2].symbol.value_or("") == "reg_undef");
    CHECK(truthTableEqual(c1, c2));
    return 0;
}

int testAigRewriteStrashAndAssocAndSa1() {
    // Circuit:
    // PIs: a=2, b=4, c=6, d=8
    // g1 (10) = a & b           (2, 4)   [single fanout -> g2]
    // g2 (12) = g1 & d          (10, 8)  [NOT AND(g1, c), so direct strash(g1, c) misses!]
    // g3 (14) = a & c           (2, 6)   [existing strash target for associative probe (a & b) & c = (a & c) & b!]
    // PO0 = g2, PO1 = g3
    const std::string aag =
        "aag 7 4 0 2 3\n"
        "2\n"
        "4\n"
        "6\n"
        "8\n"
        "12\n"
        "14\n"
        "10 2 4\n"
        "12 10 8\n"
        "14 2 6\n";
    const auto c = aig::AagParser::parseString(aag, "assoc.aag");
    rar::AigRewriteIndex idx(c);
    CHECK(idx.andCount() == 3);

    // 1. Test associative strash probe: adding sa0 source=c (lit 6) onto single-fanout g1=(a & b)
    // misses direct strash(g1, c), hits existing g3=AND(a, c) via associative probe, rewrites g1->AND(g3, b)
    // (dropping old g1 -> net 0 added ANDs!). Then removing pin 1 (d) from g2=(g1 & d) folds g2 -> AND(g3, b),
    // leaving only 2 AND gates (g3 and AND(g3, b))!
    const aig::NodeId g1 = c.findNodeByAigVar(5);  // lit 10
    const aig::NodeId g2 = c.findNodeByAigVar(6);  // lit 12
    rar::AigRewrite rw(idx);
    const rar::WireAlternative alt{
        rar::Attachment{analysis::PinFault{{g2, 1}, analysis::StuckAt::One}, g1, "test-assoc", analysis::StuckAt::Zero},
        aig::Literal(6),
    };
    rw.add(alt);
    rw.remove(alt.attachment.target);
    CHECK(rw.valid());
    CHECK(rw.associativeStrashHits() >= 1);
    CHECK(rw.andCount() == 2);
    const auto out = rw.materialize();
    CHECK(out.stats().andGates == 2);
    // Expected PO0 = (a & b & c), PO1 = (a & c)
    for (int mask = 0; mask < 16; ++mask) {
        const bool a = (mask & 1) != 0;
        const bool b = (mask & 2) != 0;
        const bool cv = (mask & 4) != 0;
        const bool d = (mask & 8) != 0;
        const auto res = out.evaluate({a, b, cv, d});
        CHECK(res[0] == (a && b && cv));
        CHECK(res[1] == (a && cv));
    }

    // Compact AagWriter must re-index cleanly to M = I + A = 4 + 2 = 6 with no holes!
    const std::string rtText = aig::AagWriter::writeString(out);
    CHECK(rtText.rfind("aag 6 4 0 2 2\n", 0) == 0);
    const auto rt = aig::AagParser::parseString(rtText, "assoc_rt.aag");
    CHECK(truthTableEqual(out, rt));

    // 2. Test sa1 addition emits pure 2-input AND (~AND(~D, S)) with zero OR/NOT nodes.
    // Circuit: PIs a=2, b=4; g1(6) = a & b; PO = g1. Adding sa1 source=1 (no-op) must keep identical truth table.
    // Adding sa1 source=~a (lit 3) onto g1=(a & b): D' = (a & b) | a = a!
    const std::string sa1Aag =
        "aag 3 2 0 1 1\n"
        "2\n"
        "4\n"
        "6\n"
        "6 2 4\n";
    const auto cSa1 = aig::AagParser::parseString(sa1Aag, "sa1.aag");
    rar::AigRewriteIndex idxSa1(cSa1);
    const aig::NodeId dg = cSa1.findNodeByAigVar(3);
    rar::AigRewrite rwSa1(idxSa1);
    const rar::WireAlternative altSa1{
        rar::Attachment{analysis::PinFault{{dg, 1}, analysis::StuckAt::One}, dg, "test-sa1", analysis::StuckAt::One},
        aig::Literal(3),  // ~a -> D' = D | ~(~a) = (a & b) | a = a
    };
    rwSa1.add(altSa1);
    CHECK(rwSa1.valid());
    const auto mSa1 = rwSa1.materialize();
    for (const auto& node : mSa1.nodes()) {
        CHECK(!node.isLogic() || node.isAnd());
    }
    // Check truth table of D' = (a & b) | a == a
    CHECK(mSa1.evaluate({false, false})[0] == false);
    CHECK(mSa1.evaluate({false, true})[0] == false);
    CHECK(mSa1.evaluate({true, false})[0] == true);
    CHECK(mSa1.evaluate({true, true})[0] == true);

    return 0;
}

int testCycleRejection() {
    // PIs a=2, b=4; g1(6) = a & b; g2(8) = g1 & a; PO = g2.
    // Trying to add g2 (lit 8) onto g1 (var 3) would form a cycle g1 -> g2 -> g1!
    const std::string aag =
        "aag 4 2 0 1 2\n"
        "2\n"
        "4\n"
        "8\n"
        "6 2 4\n"
        "8 6 2\n";
    const auto c = aig::AagParser::parseString(aag, "cyc.aag");
    rar::AigRewriteIndex idx(c);
    const aig::NodeId g1 = c.findNodeByAigVar(3);
    const aig::NodeId g2 = c.findNodeByAigVar(4);
    rar::AigRewrite rw(idx);
    const rar::WireAlternative bad{
        rar::Attachment{analysis::PinFault{{g2, 0}, analysis::StuckAt::One}, g1, "bad-cycle", analysis::StuckAt::Zero},
        aig::Literal(8),  // source = g2 which is in g1's TFO!
    };
    rw.add(bad);
    CHECK(!rw.valid());
    CHECK(rw.cycleRejected());
    return 0;
}

int testCircuitSimSoundness() {
    const auto path = std::filesystem::path(__FILE__).parent_path() / "fixtures/paper/fig1.aag";
    const auto c = aig::AagParser::parseFile(path.string());
    const auto shared = std::make_shared<const analysis::FaultContextShared>(c.clone());
    const analysis::CircuitSim sim(shared->circuit, shared->topo, 42);
    analysis::FaultContext ctxNoSim(shared, true);
    analysis::FaultContext ctxWithSim(shared, true);
    rar::SatRarEngine engNoSim(ctxNoSim);
    rar::SatRarEngine engWithSim(ctxWithSim);
    std::size_t totalSimFiltered = 0;
    for (aig::NodeId id = 0; id < shared->circuit.nodes().size(); ++id) {
        const auto& node = shared->circuit.nodes()[id];
        if (!node.isAnd()) continue;
        for (std::uint8_t pin = 0; pin < 2; ++pin) {
            for (const auto stuck : {analysis::StuckAt::Zero, analysis::StuckAt::One}) {
                const analysis::PinFault fault{{id, pin}, stuck};
                rar::SatRarOptions opt;
                opt.mode = rar::SatRarMode::SrarWire;
                opt.includeDominatorSa1 = true;
                opt.maxTrials = 2000;
                engNoSim.setPinTarget(fault);
                engNoSim.setOptions(opt);
                const auto alts0 = engNoSim.run();

                opt.sim = &sim;
                engWithSim.setPinTarget(fault);
                engWithSim.setOptions(opt);
                const auto alts1 = engWithSim.run();
                totalSimFiltered += engWithSim.statistics().simFiltered;

                std::vector<std::string> k0, k1;
                for (const auto& a : alts0) k0.push_back(rar::canonicalKey(shared->circuit, a));
                for (const auto& a : alts1) k1.push_back(rar::canonicalKey(shared->circuit, a));
                std::sort(k0.begin(), k0.end());
                std::sort(k1.begin(), k1.end());
                CHECK(k0 == k1);
            }
        }
    }
    CHECK(totalSimFiltered > 0);
    return 0;
}

}  // namespace

int main() {
    if (testSequentialAagRoundtrip() != 0) return 1;
    if (testAigRewriteStrashAndAssocAndSa1() != 0) return 1;
    if (testCycleRejection() != 0) return 1;
    if (testCircuitSimSoundness() != 0) return 1;
    std::fprintf(stderr, "test_aig_rewrite: ok\n");
    return 0;
}
