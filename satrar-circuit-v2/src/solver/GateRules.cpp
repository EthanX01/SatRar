#include "satrar/solver/GateRules.hpp"

#include <stdexcept>

namespace satrar::solver {
namespace {

struct Pins {
    std::optional<bool>* values = nullptr;
    std::size_t count = 0;
    bool changed = false;

    Pins(std::optional<bool>* pins, std::size_t totalPins) noexcept : values(pins), count(totalPins) {}

    [[nodiscard]] std::size_t inputs() const noexcept { return count - 1; }
    [[nodiscard]] std::optional<bool>& out() noexcept { return values[count - 1]; }

    /// Returns false when the new value contradicts an existing one.
    bool set(std::size_t index, bool value) noexcept {
        auto& pin = values[index];
        if (pin && *pin != value) {
            return false;
        }
        if (!pin) {
            pin = value;
            changed = true;
        }
        return true;
    }
};

bool propagateAnd(Pins& pins, bool outputIsAnd) {
    const auto n = pins.inputs();
    bool seenFalse = false;
    int unknown = 0;
    std::size_t onlyUnknown = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (!pins.values[i]) {
            ++unknown;
            onlyUnknown = i;
        } else if (!*pins.values[i]) {
            seenFalse = true;
        }
    }
    if (seenFalse) {
        if (!pins.set(n, outputIsAnd ? false : true)) {
            return false;
        }
    } else if (unknown == 0) {
        if (!pins.set(n, outputIsAnd ? true : false)) {
            return false;
        }
    }
    const auto out = pins.out();
    const bool controlling = outputIsAnd ? false : true;
    if (out && *out == (outputIsAnd ? true : false)) {
        for (std::size_t i = 0; i < n; ++i) {
            if (!pins.set(i, true)) {
                return false;
            }
        }
    }
    if (out && *out == controlling && !seenFalse && unknown == 1 && !pins.set(onlyUnknown, false)) {
        return false;
    }
    return true;
}

bool propagateOr(Pins& pins, bool outputIsOr) {
    const auto n = pins.inputs();
    bool seenTrue = false;
    int unknown = 0;
    std::size_t onlyUnknown = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (!pins.values[i]) {
            ++unknown;
            onlyUnknown = i;
        } else if (*pins.values[i]) {
            seenTrue = true;
        }
    }
    if (seenTrue) {
        if (!pins.set(n, outputIsOr ? true : false)) {
            return false;
        }
    } else if (unknown == 0) {
        if (!pins.set(n, outputIsOr ? false : true)) {
            return false;
        }
    }
    const auto out = pins.out();
    const bool controlling = outputIsOr ? true : false;
    if (out && *out == (outputIsOr ? false : true)) {
        for (std::size_t i = 0; i < n; ++i) {
            if (!pins.set(i, false)) {
                return false;
            }
        }
    }
    if (out && *out == controlling && !seenTrue && unknown == 1 && !pins.set(onlyUnknown, true)) {
        return false;
    }
    return true;
}

bool propagateXor(Pins& pins, bool oddParity) {
    const auto n = pins.inputs();
    bool parity = false;
    int unknown = 0;
    std::size_t onlyUnknown = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (!pins.values[i]) {
            ++unknown;
            onlyUnknown = i;
        } else if (*pins.values[i]) {
            parity = !parity;
        }
    }
    if (unknown == 0) {
        const bool expect = oddParity ? parity : !parity;
        if (!pins.set(n, expect)) {
            return false;
        }
    } else if (unknown == 1 && pins.out()) {
        const bool target = oddParity ? *pins.out() : !*pins.out();
        if (!pins.set(onlyUnknown, target != parity)) {
            return false;
        }
    }
    return true;
}

bool propagateBuffer(Pins& pins, bool inverted) {
    const auto in = pins.values[0];
    const auto out = pins.out();
    if (in && !pins.set(1, inverted ? !*in : *in)) {
        return false;
    }
    if (out && !pins.set(0, inverted ? !*out : *out)) {
        return false;
    }
    return true;
}

}  // namespace

bool propagateGateInPlace(GateKind kind, std::optional<bool>* rawPins, std::size_t inputCount) {
    const bool unary = kind == GateKind::Not || kind == GateKind::Buf;
    const bool parity = kind == GateKind::Xor || kind == GateKind::Xnor;
    if (rawPins == nullptr || inputCount == 0 || (unary && inputCount != 1) || (parity && inputCount < 2)) {
        throw std::invalid_argument("gate arity does not match its kind");
    }
    Pins pins(rawPins, inputCount + 1);
    for (;;) {
        pins.changed = false;
        bool ok = false;
        switch (kind) {
            case GateKind::And: ok = propagateAnd(pins, true); break;
            case GateKind::Nand: ok = propagateAnd(pins, false); break;
            case GateKind::Or: ok = propagateOr(pins, true); break;
            case GateKind::Nor: ok = propagateOr(pins, false); break;
            case GateKind::Xor: ok = propagateXor(pins, true); break;
            case GateKind::Xnor: ok = propagateXor(pins, false); break;
            case GateKind::Not: ok = propagateBuffer(pins, true); break;
            case GateKind::Buf: ok = propagateBuffer(pins, false); break;
        }
        if (!ok) {
            return false;
        }
        if (!pins.changed) {
            return true;
        }
    }
}

GatePropagation propagateGate(GateKind kind, const std::vector<std::optional<bool>>& inputs,
                              std::optional<bool> output) {
    GatePropagation result;
    std::vector<std::optional<bool>> initial = inputs;
    initial.push_back(output);
    if (!propagateGateInPlace(kind, initial.data(), inputs.size())) {
        result.conflict = true;
        return result;
    }
    result.pins = std::move(initial);
    return result;
}

}  // namespace satrar::solver
