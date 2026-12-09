#include "satrar/analysis/CircuitSim.hpp"

#include <algorithm>

namespace satrar::analysis {
namespace {

std::uint64_t splitmix64(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27u)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31u);
}

}  // namespace

CircuitSim::CircuitSim(const aig::Circuit& circuit, const std::vector<aig::NodeId>& topo, std::uint64_t seed)
    : circuit_(&circuit), values_(circuit.nodes().size()) {
    const auto& nodes = circuit.nodes();
    std::uint32_t maxVar = 0;
    for (const auto& node : nodes) {
        maxVar = std::max(maxVar, node.aagVar);
    }
    constexpr std::uint32_t kMaxDense = 1u << 21;
    if (maxVar < kMaxDense) {
        denseLimit_ = maxVar + 1u;
        varToNode_.assign(denseLimit_, aig::kInvalidNodeId);
        for (aig::NodeId id = 0; id < nodes.size(); ++id) {
            if (nodes[id].aagVar != 0u) {
                varToNode_[nodes[id].aagVar] = id;
            }
        }
    }

    if (circuit.constFalseId() != aig::kInvalidNodeId) {
        values_[circuit.constFalseId()].fill(0ULL);
    }
    if (circuit.constTrueId() != aig::kInvalidNodeId) {
        values_[circuit.constTrueId()].fill(~0ULL);
    }

    std::uint64_t rng = seed ^ (static_cast<std::uint64_t>(nodes.size()) * 0x517cc1b727220a95ULL);
    const auto& pis = circuit.primaryInputIds();
    for (std::size_t idx = 0; idx < pis.size(); ++idx) {
        auto& mask = values_[pis[idx]];
        // Reserve word 0 bits 0/1 for all-0 and all-1 corner patterns; remaining 510 bits random.
        for (std::size_t w = 0; w < kWords; ++w) {
            mask[w] = splitmix64(rng);
        }
        mask[0] &= ~1ULL;  // bit 0: all-zero input vector
        mask[0] |= 2ULL;   // bit 1: all-one input vector
    }

    const auto litWord = [&](aig::Literal lit, std::size_t w) noexcept -> std::uint64_t {
        if (lit.isConstant()) {
            return lit.valueIfConstant() ? ~0ULL : 0ULL;
        }
        const auto id = lookupNode(lit.variable());
        const std::uint64_t raw = id != aig::kInvalidNodeId ? values_[id][w] : 0ULL;
        return lit.inverted() ? ~raw : raw;
    };

    for (const auto id : topo) {
        const auto& node = nodes[id];
        if (!node.isLogic()) {
            continue;
        }
        auto& dst = values_[id];
        if (node.isAnd()) {
            const auto& in = node.andInputs();
            const bool c0 = in.left.isConstant();
            const bool c1 = in.right.isConstant();
            const aig::NodeId d0 = c0 ? aig::kInvalidNodeId : lookupNode(in.left.variable());
            const aig::NodeId d1 = c1 ? aig::kInvalidNodeId : lookupNode(in.right.variable());
            const std::uint64_t inv0 = in.left.inverted() ? ~0ULL : 0ULL;
            const std::uint64_t inv1 = in.right.inverted() ? ~0ULL : 0ULL;
            if (!c0 && !c1 && d0 != aig::kInvalidNodeId && d1 != aig::kInvalidNodeId) {
                const auto& m0 = values_[d0];
                const auto& m1 = values_[d1];
                for (std::size_t w = 0; w < kWords; ++w) {
                    dst[w] = (m0[w] ^ inv0) & (m1[w] ^ inv1);
                }
            } else {
                for (std::size_t w = 0; w < kWords; ++w) {
                    dst[w] = litWord(in.left, w) & litWord(in.right, w);
                }
            }
            continue;
        }
        const auto inputs = node.inputLiterals();
        const auto kind = node.gateKind();
        for (std::size_t w = 0; w < kWords; ++w) {
            std::uint64_t acc = 0ULL;
            switch (kind) {
                case aig::GateKind::And:
                case aig::GateKind::Nand:
                    acc = ~0ULL;
                    for (const auto edge : inputs) acc &= litWord(edge, w);
                    if (kind == aig::GateKind::Nand) acc = ~acc;
                    break;
                case aig::GateKind::Or:
                case aig::GateKind::Nor:
                    acc = 0ULL;
                    for (const auto edge : inputs) acc |= litWord(edge, w);
                    if (kind == aig::GateKind::Nor) acc = ~acc;
                    break;
                case aig::GateKind::Xor:
                case aig::GateKind::Xnor:
                    acc = 0ULL;
                    for (const auto edge : inputs) acc ^= litWord(edge, w);
                    if (kind == aig::GateKind::Xnor) acc = ~acc;
                    break;
                case aig::GateKind::Not:
                    acc = ~litWord(inputs[0], w);
                    break;
                case aig::GateKind::Buf:
                    acc = litWord(inputs[0], w);
                    break;
            }
            dst[w] = acc;
        }
    }
}

aig::NodeId CircuitSim::lookupNode(std::uint32_t var) const noexcept {
    if (var < denseLimit_) {
        return varToNode_[var];
    }
    return circuit_ ? circuit_->findNodeByAigVar(var) : aig::kInvalidNodeId;
}

CircuitSim::Mask CircuitSim::conjunctionMask(const std::vector<aig::Literal>& requirements) const noexcept {
    Mask mask;
    mask.fill(~0ULL);
    if (values_.empty()) {
        mask.fill(0ULL);
        return mask;
    }
    for (const auto lit : requirements) {
        if (lit.isConstant()) {
            if (!lit.valueIfConstant()) {
                mask.fill(0ULL);
                return mask;
            }
            continue;
        }
        const auto id = lookupNode(lit.variable());
        if (id == aig::kInvalidNodeId) {
            mask.fill(0ULL);
            return mask;
        }
        const auto& v = values_[id];
        const std::uint64_t inv = lit.inverted() ? ~0ULL : 0ULL;
        std::uint64_t alive = 0ULL;
        for (std::size_t w = 0; w < kWords; ++w) {
            mask[w] &= (v[w] ^ inv);
            alive |= mask[w];
        }
        if (alive == 0ULL) {
            return mask;
        }
    }
    return mask;
}

bool CircuitSim::intersects(const Mask& mask, aig::Literal lit) const noexcept {
    if (values_.empty()) {
        return false;
    }
    if (lit.isConstant()) {
        return lit.valueIfConstant() && any(mask);
    }
    const auto id = lookupNode(lit.variable());
    if (id == aig::kInvalidNodeId) {
        return false;
    }
    const auto& v = values_[id];
    const std::uint64_t inv = lit.inverted() ? ~0ULL : 0ULL;
    for (std::size_t w = 0; w < kWords; ++w) {
        if ((mask[w] & (v[w] ^ inv)) != 0ULL) {
            return true;
        }
    }
    return false;
}

}  // namespace satrar::analysis
