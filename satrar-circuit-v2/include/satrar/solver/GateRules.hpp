#pragma once

#include "satrar/aig/GateKind.hpp"

#include <optional>
#include <vector>

namespace satrar::solver {

using GateKind = aig::GateKind;
using aig::gateKindName;

struct GatePropagation {
    bool conflict = false;
    /// Input pins in order, then the output. A missing value is still free.
    std::vector<std::optional<bool>> pins;
};

/// Unit-propagation closure of one gate. See aig::GateKind for the functions.
[[nodiscard]] GatePropagation propagateGate(GateKind kind, const std::vector<std::optional<bool>>& inputs,
                                            std::optional<bool> output);

/// Allocation-free in-place closure over pins[0..inputCount-1] (inputs) and pins[inputCount] (output).
/// Returns false on conflict.
[[nodiscard]] bool propagateGateInPlace(GateKind kind, std::optional<bool>* pins, std::size_t inputCount);

}  // namespace satrar::solver
