#pragma once

#include <cstdint>
#include <vector>

namespace satrar::aig {

/// Combinational gate kinds. AND, NAND, OR, NOR, XOR and XNOR may have several inputs.
/// NOT and BUF have one input. XOR is 1 exactly when an odd number of inputs are 1.
/// XNOR is 1 exactly when an even number of inputs are 1.
enum class GateKind { And, Nand, Or, Nor, Xor, Xnor, Not, Buf };

[[nodiscard]] const char* gateKindName(GateKind kind) noexcept;
[[nodiscard]] bool evaluateGate(GateKind kind, const std::vector<bool>& inputs);

}  // namespace satrar::aig
