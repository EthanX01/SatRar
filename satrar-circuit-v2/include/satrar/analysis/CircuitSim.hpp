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
