#pragma once

#include "satrar/aig/Circuit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace satrar::analysis {

/// Combinational 512-bit bit-parallel simulation of a circuit revision.
/// Treats every entry of primaryInputIds() (true PIs + sequential latch Qs) as free combinational inputs,
/// matching the exact combinational frame of ABC `&cec` and gate-native FaultContext.
/// Used strictly as a sound reject filter: if a concrete simulated vector satisfies all fault requirements
/// AND evaluates `lit == 1`, then `requirements AND lit` is guaranteed satisfiable (cannot conflict).
class CircuitSim {
public:
    static constexpr std::size_t kWords = 8;  // 512 combinational simulation vectors
    using Mask = std::array<std::uint64_t, kWords>;

    CircuitSim() = default;
    CircuitSim(const aig::Circuit& circuit, const std::vector<aig::NodeId>& topo, std::uint64_t seed = 0x9e3779b97f4a7c15ULL);

    [[nodiscard]] bool empty() const noexcept { return values_.empty(); }

    /// Compute the bitmask of simulation vectors satisfying every literal in `requirements`.
    [[nodiscard]] Mask conjunctionMask(const std::vector<aig::Literal>& requirements) const noexcept;

    /// Returns true iff `mask` is non-zero (at least one simulated vector satisfies all requirements).
    [[nodiscard]] static bool any(const Mask& mask) noexcept {
        std::uint64_t acc = 0;
        for (std::size_t w = 0; w < kWords; ++w) {
            acc |= mask[w];
        }
        return acc != 0;
    }

    /// Returns true iff there exists a simulated vector in `mask` where `lit` evaluates to true.
    [[nodiscard]] bool intersects(const Mask& mask, aig::Literal lit) const noexcept;

    /// Fast pre-resolved variant avoiding repeated variable->NodeId lookup in tight inner loops.
    [[nodiscard]] bool intersectsNode(const Mask& mask, aig::NodeId id, bool inverted) const noexcept {
        if (id >= values_.size()) {
            return false;
        }
        const auto& v = values_[id];
        const std::uint64_t inv = inverted ? ~0ULL : 0ULL;
        for (std::size_t w = 0; w < kWords; ++w) {
            if ((mask[w] & (v[w] ^ inv)) != 0ULL) {
                return true;
            }
        }
        return false;
    }

    /// Count simulated vectors in `mask` where `(id, inverted)` evaluates to true.
    [[nodiscard]] std::uint32_t intersectionPopcount(const Mask& mask, aig::NodeId id, bool inverted) const noexcept {
        if (id >= values_.size()) {
            return 0u;
        }
        const auto& v = values_[id];
        const std::uint64_t inv = inverted ? ~0ULL : 0ULL;
        std::uint32_t count = 0u;
        for (std::size_t w = 0; w < kWords; ++w) {
            count += static_cast<std::uint32_t>(__builtin_popcountll(mask[w] & (v[w] ^ inv)));
        }
        return count;
    }

    /// Sound 2-literal reject filter: returns true iff a simulated vector in `mask` satisfies BOTH literals.
    [[nodiscard]] bool intersectsPair(const Mask& mask, aig::NodeId id1, bool inv1,
                                      aig::NodeId id2, bool inv2) const noexcept {
        if (id1 >= values_.size() || id2 >= values_.size()) {
            return false;
        }
        const auto& v1 = values_[id1];
        const auto& v2 = values_[id2];
        const std::uint64_t m1 = inv1 ? ~0ULL : 0ULL;
        const std::uint64_t m2 = inv2 ? ~0ULL : 0ULL;
        for (std::size_t w = 0; w < kWords; ++w) {
            if ((mask[w] & (v1[w] ^ m1) & (v2[w] ^ m2)) != 0ULL) {
                return true;
            }
        }
        return false;
    }

    /// Returns true iff `lit` evaluates to `true` on every vector in `mask` (never used as proof, only heuristic).
    [[nodiscard]] const Mask& nodeValue(aig::NodeId id) const noexcept { return values_[id]; }

private:
    const aig::Circuit* circuit_ = nullptr;
    std::vector<Mask> values_;
    std::vector<aig::NodeId> varToNode_;
    std::uint32_t denseLimit_ = 0;

    [[nodiscard]] aig::NodeId lookupNode(std::uint32_t var) const noexcept;
};

}  // namespace satrar::analysis
