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

void CexPatternBank::init(std::size_t nPis, std::uint64_t seed) {
    numPis = nPis;
    nextSlot = 0;
    populated = 0;
    piWords.assign(nPis, {});
    std::uint64_t rng = seed ^ (static_cast<std::uint64_t>(nPis) * 0x9e3779b97f4a7c15ULL);
    for (std::size_t i = 0; i < nPis; ++i) {
        // Initialize with p=0.25, p=0.75, p=0.0625, p=0.9375 biased words until real CEXs overwrite slots.
        piWords[i][0] = splitmix64(rng) & splitmix64(rng);
        piWords[i][1] = splitmix64(rng) | splitmix64(rng);
        piWords[i][2] = splitmix64(rng) & splitmix64(rng) & splitmix64(rng) & splitmix64(rng);
        piWords[i][3] = splitmix64(rng) | splitmix64(rng) | splitmix64(rng) | splitmix64(rng);
    }
}

void CexPatternBank::injectPartial(const std::vector<std::pair<std::uint32_t, bool>>& assigned,
                                   std::uint64_t& rngState) {
    if (numPis == 0 || piWords.size() != numPis) {
        return;
    }
    const std::size_t slot = nextSlot % kCexBits;
    const std::size_t w = slot >> 6u;
    const std::uint64_t bit = 1ULL << (slot & 63u);
    const std::uint64_t clearMask = ~bit;

    // Fill all PIs with a fresh random completion for this slot first (fast 1-bit per PI).
    std::uint64_t randBits = 0;
    unsigned avail = 0;
    for (std::size_t i = 0; i < numPis; ++i) {
        if (avail == 0) {
            randBits = splitmix64(rngState);
            avail = 64;
        }
        if ((randBits & 1ULL) != 0ULL) {
            piWords[i][w] |= bit;
        } else {
            piWords[i][w] &= clearMask;
        }
        randBits >>= 1u;
        --avail;
    }
    // Overwrite explicitly implied/assigned PIs with their exact solver witness values.
    for (const auto& [piIdx, val] : assigned) {
        if (piIdx < numPis) {
            if (val) {
                piWords[piIdx][w] |= bit;
            } else {
                piWords[piIdx][w] &= clearMask;
            }
        }
    }
    nextSlot = (slot + 1u) % kCexBits;
    if (populated < kCexBits) {
        ++populated;
    }
}

CircuitSim::CircuitSim(const aig::Circuit& circuit, const std::vector<aig::NodeId>& topo,
                       std::uint64_t seed, const CexPatternBank* cexBank)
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
    if (denseLimit_ > 0) {
        varToPiIndex_.assign(denseLimit_, UINT32_MAX);
        for (std::size_t idx = 0; idx < pis.size(); ++idx) {
            const auto var = nodes[pis[idx]].aagVar;
            if (var < denseLimit_) {
                varToPiIndex_[var] = static_cast<std::uint32_t>(idx);
            }
        }
    }
    const bool useCex = cexBank != nullptr && cexBank->numPis == pis.size() && cexBank->piWords.size() == pis.size();
    for (std::size_t idx = 0; idx < pis.size(); ++idx) {
        auto& mask = values_[pis[idx]];
        // Words 0..7 (512 bits): uniform random (+ bit 0 all-0, bit 1 all-1).
        for (std::size_t w = 0; w < 8; ++w) {
            mask[w] = splitmix64(rng);
        }
        mask[0] &= ~1ULL;  // bit 0: all-zero input vector
        mask[0] |= 2ULL;   // bit 1: all-one input vector

        // Words 8..9 (128 bits): biased low-density (p=0.125) and high-density (p=0.875) patterns.
        mask[8] = splitmix64(rng) & splitmix64(rng) & splitmix64(rng);
        mask[9] = splitmix64(rng) | splitmix64(rng) | splitmix64(rng);

        // Words 10..11 (128 bits): distance-1 flip patterns around two base vectors (TCAD'22).
        const std::uint64_t base0 = (splitmix64(rng) & 1ULL) ? ~0ULL : 0ULL;
        const std::uint64_t base1 = (splitmix64(rng) & 1ULL) ? ~0ULL : 0ULL;
        mask[10] = base0 ^ (1ULL << (idx & 63u));
        mask[11] = base1 ^ (1ULL << ((idx * 17u + 7u) & 63u));

        // Words 12..15 (256 bits): dynamic CEX-guided pattern bank (or biased p=0.25/0.75 fallback).
        if (useCex) {
            for (std::size_t cw = 0; cw < CexPatternBank::kCexWords; ++cw) {
                mask[12 + cw] = cexBank->piWords[idx][cw];
            }
        } else {
            mask[12] = splitmix64(rng) & splitmix64(rng);
            mask[13] = splitmix64(rng) | splitmix64(rng);
            mask[14] = splitmix64(rng) & splitmix64(rng) & splitmix64(rng) & splitmix64(rng);
            mask[15] = splitmix64(rng) | splitmix64(rng) | splitmix64(rng) | splitmix64(rng);
        }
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
