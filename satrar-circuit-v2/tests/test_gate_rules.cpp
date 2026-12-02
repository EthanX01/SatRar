#include "satrar/solver/GateRules.hpp"

#include <cstdio>
#include <optional>
#include <vector>

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "FAIL %s:%d (%s)\n", __FILE__, __LINE__, #cond);            \
            return 1;                                                                        \
        }                                                                                    \
    } while (0)

using satrar::solver::GateKind;
using satrar::solver::propagateGate;

namespace {

bool evaluate(GateKind kind, const std::vector<bool>& inputs) {
    switch (kind) {
        case GateKind::And:
        case GateKind::Nand: {
            bool all = true;
            for (const bool bit : inputs) {
                all = all && bit;
            }
            return kind == GateKind::And ? all : !all;
        }
        case GateKind::Or:
        case GateKind::Nor: {
            bool any = false;
            for (const bool bit : inputs) {
                any = any || bit;
            }
            return kind == GateKind::Or ? any : !any;
        }
        case GateKind::Xor:
        case GateKind::Xnor: {
            bool parity = false;
            for (const bool bit : inputs) {
                parity = parity != bit;
            }
            return kind == GateKind::Xor ? parity : !parity;
        }
        case GateKind::Not: return !inputs.at(0);
        case GateKind::Buf: return inputs.at(0);
    }
    return false;
}

int closureMatchesTruth(GateKind kind, std::size_t inputCount) {
    const std::size_t pinCount = inputCount + 1;
    int assignments = 1;
    for (std::size_t i = 0; i < pinCount; ++i) {
        assignments *= 3;
    }
    for (int code = 0; code < assignments; ++code) {
        std::vector<std::optional<bool>> partial(pinCount);
        int rest = code;
        for (std::size_t i = 0; i < pinCount; ++i) {
            const int digit = rest % 3;
            rest /= 3;
            if (digit < 2) {
                partial[i] = digit == 1;
            }
        }
        std::vector<std::optional<bool>> forced(pinCount);
        bool any = false;
        const int models = 1 << static_cast<int>(inputCount);
        for (int model = 0; model < models; ++model) {
            std::vector<bool> inputs(inputCount);
            bool consistent = true;
            for (std::size_t i = 0; i < inputCount; ++i) {
                inputs[i] = ((model >> static_cast<int>(i)) & 1) != 0;
                if (partial[i] && *partial[i] != inputs[i]) {
                    consistent = false;
                }
            }
            const bool output = evaluate(kind, inputs);
            if (partial.back() && *partial.back() != output) {
                consistent = false;
            }
            if (!consistent) {
                continue;
            }
            std::vector<bool> values = inputs;
            values.push_back(output);
            if (!any) {
                for (std::size_t i = 0; i < pinCount; ++i) {
                    forced[i] = values[i];
                }
                any = true;
            } else {
                for (std::size_t i = 0; i < pinCount; ++i) {
                    if (forced[i] && *forced[i] != values[i]) {
                        forced[i].reset();
                    }
                }
            }
        }
        std::vector<std::optional<bool>> inputs(partial.begin(), partial.end() - 1);
        const auto got = propagateGate(kind, inputs, partial.back());
        if (!any) {
            if (!got.conflict) {
                std::fprintf(stderr, "expected conflict %s code=%d\n", satrar::solver::gateKindName(kind), code);
                return 1;
            }
            continue;
        }
        if (got.conflict || got.pins.size() != pinCount) {
            std::fprintf(stderr, "unexpected conflict %s code=%d\n", satrar::solver::gateKindName(kind), code);
            return 1;
        }
        for (std::size_t i = 0; i < pinCount; ++i) {
            if (forced[i] && got.pins[i] != forced[i]) {
                std::fprintf(stderr, "missed implication %s pin=%zu code=%d\n", satrar::solver::gateKindName(kind),
                             i, code);
                return 1;
            }
            if (!forced[i] && got.pins[i]) {
                std::fprintf(stderr, "extra implication %s pin=%zu code=%d\n", satrar::solver::gateKindName(kind), i,
                             code);
                return 1;
            }
        }
    }
    return 0;
}

}  // namespace

int main() {
    const GateKind symmetric[] = {GateKind::And, GateKind::Nand, GateKind::Or, GateKind::Nor};
    for (const auto kind : symmetric) {
        for (std::size_t inputs = 1; inputs <= 4; ++inputs) {
            CHECK(closureMatchesTruth(kind, inputs) == 0);
        }
    }
    for (const auto kind : {GateKind::Xor, GateKind::Xnor}) {
        for (std::size_t inputs = 2; inputs <= 4; ++inputs) {
            CHECK(closureMatchesTruth(kind, inputs) == 0);
        }
    }
    CHECK(closureMatchesTruth(GateKind::Not, 1) == 0);
    CHECK(closureMatchesTruth(GateKind::Buf, 1) == 0);
    std::fprintf(stderr, "test_gate_rules: ok\n");
    return 0;
}
