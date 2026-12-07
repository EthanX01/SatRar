#include "satrar/aig/GateKind.hpp"

#include <stdexcept>

namespace satrar::aig {

const char* gateKindName(GateKind kind) noexcept {
    switch (kind) {
        case GateKind::And: return "and";
        case GateKind::Nand: return "nand";
        case GateKind::Or: return "or";
        case GateKind::Nor: return "nor";
        case GateKind::Xor: return "xor";
        case GateKind::Xnor: return "xnor";
        case GateKind::Not: return "not";
        case GateKind::Buf: return "buf";
    }
    return "unknown";
}

bool evaluateGate(GateKind kind, const std::vector<bool>& inputs) {
    switch (kind) {
        case GateKind::And:
        case GateKind::Nand: {
            if (inputs.empty()) {
                throw std::invalid_argument("AND requires an input");
            }
            bool all = true;
            for (const bool bit : inputs) {
                all = all && bit;
            }
            return kind == GateKind::And ? all : !all;
        }
        case GateKind::Or:
        case GateKind::Nor: {
            if (inputs.empty()) {
                throw std::invalid_argument("OR requires an input");
            }
            bool any = false;
            for (const bool bit : inputs) {
                any = any || bit;
            }
            return kind == GateKind::Or ? any : !any;
        }
        case GateKind::Xor:
        case GateKind::Xnor: {
            if (inputs.size() < 2) {
                throw std::invalid_argument("XOR requires two inputs");
            }
            bool parity = false;
            for (const bool bit : inputs) {
                parity = parity != bit;
            }
            return kind == GateKind::Xor ? parity : !parity;
        }
        case GateKind::Not:
            if (inputs.size() != 1) {
                throw std::invalid_argument("NOT requires one input");
            }
            return !inputs[0];
        case GateKind::Buf:
            if (inputs.size() != 1) {
                throw std::invalid_argument("BUF requires one input");
            }
            return inputs[0];
    }
    throw std::invalid_argument("unknown gate");
}

}  // namespace satrar::aig
