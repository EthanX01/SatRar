#pragma once

#include "satrar/aig/Circuit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace satrar::analysis {

/// Ring buffer of up to 256 combinational PI assignments harvested from gate-native BCP/SAT witnesses
/// (TCAD'22 simulation-guided paradigm). Stored strictly on the PI+LatchQ boundary so every vector
/// is re-simulated forward from scratch on any revision (100% sound, never reuses internal node state).
struct CexPatternBank {
    static constexpr std::size_t kCexWords = 4;  // 256 CEX-guided pattern slots
    static constexpr std::size_t kCexBits = kCexWords * 64;

    std::size_t numPis = 0;
    std::size_t nextSlot = 0;
    std::size_t populated = 0;
    std::vector<std::array<std::uint64_t, kCexWords>> piWords;  // [piIndex][word]

    void init(std::size_t nPis, std::uint64_t seed = 0x243f6a8885a308d3ULL);

    /// Inject one concrete (or partial-completed) PI assignment into the next ring slot.
    /// `assigned` holds pairs of (piIndex, bitValue); unassigned PIs are filled pseudo-randomly.
    void injectPartial(const std::vector<std::pair<std::uint32_t, bool>>& assigned, std::uint64_t& rngState);
};

/// Combinational 1024-bit bit-parallel simulation of a circuit revision:
///   Words  0..7  (512 bits): uniform random + all-0 / all-1 corner vectors
///   Words  8..9  (128 bits): sparse low-density (p=0.125) & high-density (p=0.875) patterns
///   Words 10..11 (128 bits): distance-1 single-PI/group flip patterns around random bases
///   Words 12..15 (256 bits): dynamic CEX-guided pattern bank (or p=0.25/0.75 fallback)
/// Treats every entry of primaryInputIds() (true PIs + sequential latch Qs) as free combinational inputs,
/// matching the exact combinational frame of ABC `&cec` and gate-native FaultContext.
/// Used strictly as a sound reject filter.
class CircuitSim {
public:
    static constexpr std::size_t kWords = 16;  // 1024 combinational simulation vectors
    using Mask = std::array<std::uint64_t, kWords>;

    CircuitSim() = default;
    CircuitSim(const aig::Circuit& circuit, const std::vector<aig::NodeId>& topo,
               std::uint64_t seed = 0x9e3779b97f4a7c15ULL, const CexPatternBank* cexBank = nullptr);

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

    /// O(1) lookup of PI index (in primaryInputIds()) for an AIGER variable, or UINT32_MAX if not a PI.
    [[nodiscard]] std::uint32_t piIndexOfVar(std::uint32_t var) const noexcept {
        return var < varToPiIndex_.size() ? varToPiIndex_[var] : UINT32_MAX;
    }

private:
    const aig::Circuit* circuit_ = nullptr;
    std::vector<Mask> values_;
    std::vector<aig::NodeId> varToNode_;
    std::vector<std::uint32_t> varToPiIndex_;
    std::uint32_t denseLimit_ = 0;

    [[nodiscard]] aig::NodeId lookupNode(std::uint32_t var) const noexcept;
};

}  // namespace satrar::analysis
