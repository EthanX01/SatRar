#pragma once

#include <optional>
#include <vector>

namespace satrar::solver {

/// Combinational gates used by the BENCH netlists. Inputs may be more than two
/// for AND, NAND, OR, NOR, XOR and XNOR. NOT and BUF take one input.
enum class GateKind { And, Nand, Or, Nor, Xor, Xnor, Not, Buf };

[[nodiscard]] const char* gateKindName(GateKind kind) noexcept;

struct GatePropagation {
    bool conflict = false;
    /// Input pins in order, then the output. A missing value is still free.
    std::vector<std::optional<bool>> pins;
};

/// Unit-propagation closure of one gate.
/// XOR output is 1 exactly when an odd number of inputs are 1.
/// XNOR output is 1 exactly when an even number of inputs are 1.
[[nodiscard]] GatePropagation propagateGate(GateKind kind, const std::vector<std::optional<bool>>& inputs,
                                            std::optional<bool> output);

}  // namespace satrar::solver
