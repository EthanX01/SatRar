#include "satrar/aig/BenchParser.hpp"
#include "satrar/aig/Circuit.hpp"
#include "satrar/aig/GateKind.hpp"
#include "satrar/analysis/FaultContext.hpp"
#include "satrar/rar/RarVerifier.hpp"
#include "satrar/rar/SatRarEngine.hpp"
#include "satrar/solver/GateNet.hpp"
#include "satrar/solver/SolverSession.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <vector>

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #cond);            \
            return 1;                                                                        \
        }                                                                                    \
    } while (0)

using satrar::aig::Circuit;
using satrar::aig::GateKind;
using satrar::aig::Literal;

namespace {

Circuit gateCircuit(GateKind kind, const std::vector<Literal>& inputs) {
    Circuit circuit;
    circuit.addConstantNode(false);
    circuit.addConstantNode(true);
    std::vector<std::uint32_t> seen;
    for (const auto edge : inputs) {
        if (edge.isConstant() || std::find(seen.begin(), seen.end(), edge.variable()) != seen.end()) {
            continue;
        }
        circuit.addPrimaryInput(edge.variable());
        seen.push_back(edge.variable());
    }
    circuit.addLogicGate(20, kind, inputs);
    circuit.addPrimaryOutput(Literal::fromVariable(20));
    circuit.validate();
    return circuit;
}

int closureMatches(GateKind kind, const std::vector<Literal>& inputs) {
    const auto circuit = gateCircuit(kind, inputs);
    const auto output = Literal::fromVariable(20);
    std::vector<Literal> pins = inputs;
    pins.push_back(output);
    int assignments = 1;
    for (std::size_t i = 0; i < pins.size(); ++i) {
        assignments *= 3;
    }
    for (int code = 0; code < assignments; ++code) {
        std::vector<std::optional<bool>> partial(pins.size());
        int rest = code;
        for (std::size_t i = 0; i < pins.size(); ++i) {
            const int digit = rest % 3;
            rest /= 3;
            if (digit < 2) {
                partial[i] = digit == 1;
            }
        }
        const auto inputCount = inputs.size();
        const int models = 1 << static_cast<int>(circuit.primaryInputIds().size());
        std::vector<std::optional<bool>> forced(pins.size());
        bool any = false;
        for (int model = 0; model < models; ++model) {
            std::vector<bool> pi(circuit.primaryInputIds().size());
            for (std::size_t i = 0; i < pi.size(); ++i) {
                pi[i] = ((model >> static_cast<int>(i)) & 1) != 0;
            }
            std::vector<bool> bits;
            bool consistent = true;
            for (std::size_t i = 0; i < inputCount; ++i) {
                bool value = false;
                if (inputs[i].isConstant()) {
                    value = inputs[i].valueIfConstant();
                } else {
                    const auto index = static_cast<std::size_t>(
                        std::find(circuit.primaryInputIds().begin(), circuit.primaryInputIds().end(),
                                  circuit.findNodeByAigVar(inputs[i].variable())) -
                        circuit.primaryInputIds().begin());
                    value = inputs[i].inverted() ? !pi[index] : pi[index];
                }
                bits.push_back(value);
                if (partial[i] && *partial[i] != value) {
                    consistent = false;
                }
            }
            const bool out = satrar::aig::evaluateGate(kind, bits);
            if (partial.back() && *partial.back() != out) {
                consistent = false;
            }
            if (!consistent) {
                continue;
            }
            std::vector<bool> values = bits;
            values.push_back(out);
            if (!any) {
                for (std::size_t i = 0; i < values.size(); ++i) {
                    forced[i] = values[i];
                }
                any = true;
            } else {
                for (std::size_t i = 0; i < values.size(); ++i) {
                    if (forced[i] && *forced[i] != values[i]) {
                        forced[i].reset();
                    }
                }
            }
        }
        satrar::solver::GateNet net(circuit);
        satrar::solver::SolverSession session(net);
        std::vector<Literal> assumptions;
        for (std::size_t i = 0; i < pins.size(); ++i) {
            if (!partial[i] || pins[i].isConstant()) {
                continue;
            }
            assumptions.push_back(*partial[i] ? pins[i] : ~pins[i]);
        }
        const auto state = session.setAssumptions(assumptions);
        if (!any) {
            if (state != satrar::solver::QueryState::Conflict) {
                std::fprintf(stderr, "expected conflict %s code=%d\n", satrar::aig::gateKindName(kind), code);
                return 1;
            }
            continue;
        }
        if (state == satrar::solver::QueryState::Conflict) {
            std::fprintf(stderr, "unexpected conflict %s code=%d\n", satrar::aig::gateKindName(kind), code);
            return 1;
        }
        for (std::size_t i = 0; i < pins.size(); ++i) {
            if (pins[i].isConstant()) {
                continue;
            }
            const auto got = session.value(pins[i]);
            if (forced[i] && got != *forced[i]) {
                std::fprintf(stderr, "missed %s pin=%zu code=%d\n", satrar::aig::gateKindName(kind), i, code);
                return 1;
            }
            if (!forced[i] && got) {
                std::fprintf(stderr, "extra %s pin=%zu code=%d\n", satrar::aig::gateKindName(kind), i, code);
                return 1;
            }
        }
    }
    return 0;
}

}  // namespace

int main() {
    const Literal a = Literal::fromVariable(1);
    const Literal b = Literal::fromVariable(2);
    const Literal c = Literal::fromVariable(3);
    for (const auto kind : {GateKind::And, GateKind::Nand, GateKind::Or, GateKind::Nor, GateKind::Xor,
                            GateKind::Xnor}) {
        CHECK(closureMatches(kind, {a, b}) == 0);
    }
    CHECK(closureMatches(GateKind::Nand, {a, b, c}) == 0);
    CHECK(closureMatches(GateKind::Not, {a}) == 0);
    CHECK(closureMatches(GateKind::Buf, {a}) == 0);
    CHECK(closureMatches(GateKind::Nand, {a, ~a}) == 0);

    const char* bench =
        "INPUT(a)\nINPUT(b)\nOUTPUT(y)\n"
        "n1 = NOT(a)\n"
        "n2 = NAND(n1, b)\n"
        "n3 = OR(a, b)\n"
        "n4 = NOR(n3, a)\n"
        "n5 = XOR(a, b)\n"
        "n6 = XNOR(n5, b)\n"
        "n7 = BUF(n6)\n"
        "n8 = AND(n2, n4, n7)\n"
        "y = NAND(n8, n8)\n";
    const auto circuit = satrar::aig::BenchParser::parse(bench);
    CHECK(circuit.stats().logicGates >= 7);
    for (int mask = 0; mask < 4; ++mask) {
        const bool av = (mask & 1) != 0;
        const bool bv = (mask & 2) != 0;
        const bool n1 = !av;
        const bool n2 = !(n1 && bv);
        const bool n3 = av || bv;
        const bool n4 = !(n3 || av);
        const bool n5 = av != bv;
        const bool n6 = !(n5 != bv);
        const bool n7 = n6;
        const bool n8 = n2 && n4 && n7;
        const bool y = !n8;
        const auto got = circuit.evaluate({av, bv});
        CHECK(got.size() == 1 && got[0] == y);
        CHECK(circuit.strashToAig().evaluate({av, bv}) == got);
    }

    const auto c432 = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                      "satrar-cpp/benchmarks/inputs/iscas85/c432.bench";
    const auto iscas = satrar::aig::BenchParser::parseFile(c432.string());
    CHECK(iscas.stats().logicGates > 0);
    const auto flat = iscas.strashToAig();
    for (int mask = 0; mask < 16; ++mask) {
        std::vector<bool> pi(iscas.primaryInputIds().size());
        for (std::size_t i = 0; i < pi.size(); ++i) {
            pi[i] = ((mask >> (i % 4)) & 1) != 0;
        }
        CHECK(iscas.evaluate(pi) == flat.evaluate(pi));
    }

    satrar::analysis::FaultContext context(iscas.clone());
    satrar::rar::SatRarEngine engine(context);
    satrar::rar::SatRarOptions options;
    options.mode = satrar::rar::SatRarMode::SrarWire;
    engine.setOptions(options);
    const satrar::rar::RarVerifier verifier;
    bool verified = false;
    for (const auto id : iscas.topologicalOrder()) {
        const auto& node = iscas.nodes()[id];
        if (!node.isLogic()) {
            continue;
        }
        for (std::uint8_t pin = 0; pin < node.inputLiterals().size() && !verified; ++pin) {
            for (const auto stuck : {satrar::analysis::StuckAt::Zero, satrar::analysis::StuckAt::One}) {
                engine.setPinTarget({{id, pin}, stuck});
                const auto found = engine.run();
                if (found.empty()) {
                    continue;
                }
                const auto result = verifier.verify(iscas, found.front(), 20);
                if (result.acceptance != satrar::rar::RarAcceptance::Accepted) {
                    std::fprintf(stderr, "c432 candidate rejected: %s\n", result.message.c_str());
                    return 1;
                }
                verified = true;
                break;
            }
        }
    }
    CHECK(verified);

    satrar::analysis::FaultContext cached(iscas.clone(), true);
    satrar::rar::SatRarEngine cachedEngine(cached);
    options.mode = satrar::rar::SatRarMode::SrarGate;
    options.maxTrials = 200;
    engine.setOptions(options);
    cachedEngine.setOptions(options);
    std::size_t cacheHits = 0;
    std::size_t queries = 0;
    std::size_t totalCandidates = 0;
    std::size_t totalConflicts = 0;
    std::size_t totalRedundantDominators = 0;
    std::size_t totalTrials = 0;
    std::uint64_t parityHash = 14695981039346656037ULL;
    const auto mixByte = [&](std::uint8_t byte) {
        parityHash ^= byte;
        parityHash *= 1099511628211ULL;
    };
    const auto mixU64 = [&](std::uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            mixByte(static_cast<std::uint8_t>((value >> shift) & 0xffu));
        }
    };
    for (const auto id : iscas.topologicalOrder()) {
        const auto& node = iscas.nodes()[id];
        if (!node.isLogic()) continue;
        for (std::uint8_t pin = 0; pin < node.inputLiterals().size(); ++pin) {
            for (const auto stuck : {satrar::analysis::StuckAt::Zero, satrar::analysis::StuckAt::One}) {
                const satrar::analysis::PinFault fault{{id, pin}, stuck};
                engine.setPinTarget(fault);
                cachedEngine.setPinTarget(fault);
                const auto expected = engine.run();
                const auto got = cachedEngine.run();
                CHECK(engine.statistics().targetConflict == cachedEngine.statistics().targetConflict);
                CHECK(engine.statistics().redundantDominators == cachedEngine.statistics().redundantDominators);
                CHECK(engine.statistics().trials == cachedEngine.statistics().trials);
                CHECK(expected.size() == got.size());
                totalCandidates += expected.size();
                totalConflicts += engine.statistics().targetConflict ? 1u : 0u;
                totalRedundantDominators += engine.statistics().redundantDominators;
                totalTrials += engine.statistics().trials;
                mixU64(queries);
                mixU64(engine.statistics().targetConflict ? 1u : 0u);
                mixU64(engine.statistics().redundantDominators);
                mixU64(engine.statistics().trials);
                mixU64(expected.size());
                for (std::size_t i = 0; i < expected.size(); ++i) {
                    const auto expectedKey = satrar::rar::canonicalKey(iscas, expected[i]);
                    const auto gotKey = satrar::rar::canonicalKey(iscas, got[i]);
                    CHECK(expectedKey == gotKey);
                    for (const char ch : expectedKey) {
                        mixByte(static_cast<std::uint8_t>(ch));
                    }
                    mixByte(0u);
                }
                if (engine.statistics().targetConflict) {
                    satrar::solver::Budget exactBudget;
                    exactBudget.decisionLimit = 5000;
                    satrar::analysis::FaultContext exactCtx(iscas.clone());
                    exactCtx.setPinFault(fault);
                    const auto exactAns = exactCtx.solveDetection({}, exactBudget, true);
                    CHECK(exactAns.state == satrar::solver::SolveState::Unsat);
                }
                cacheHits += cached.profile().projectionCacheHits;
                ++queries;
            }
        }
    }
    CHECK(queries == 672);
    CHECK(totalCandidates == 1755);
    CHECK(totalConflicts == 1);
    CHECK(totalRedundantDominators == 0);
    CHECK(totalTrials == 28243);
    CHECK(parityHash == 0x4f4166bbcf1dc82eULL);
    CHECK(cacheHits == 1);
    std::fprintf(stderr,
                 "test_gate_engine: cache parity queries=%zu candidates=%zu conflicts=%zu red_dom=%zu trials=%zu hash=0x%016llx hits=%zu\n",
                 queries, totalCandidates, totalConflicts, totalRedundantDominators, totalTrials,
                 static_cast<unsigned long long>(parityHash), cacheHits);
    std::fprintf(stderr, "test_gate_engine: ok\n");
    return 0;
}
