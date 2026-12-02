#include "satrar/solver/GateRules.hpp"

#include <stdexcept>

namespace satrar::solver {
namespace {

struct Pins {
    std::vector<std::optional<bool>> values;
    bool changed = false;

    explicit Pins(std::vector<std::optional<bool>> pins) : values(std::move(pins)) {}

    [[nodiscard]] std::size_t inputs() const noexcept { return values.size() - 1; }
    [[nodiscard]] std::optional<bool>& out() noexcept { return values.back(); }

    /// Returns false when the new value contradicts an existing one.
    bool set(std::size_t index, bool value) {
        auto& pin = values.at(index);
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

GatePropagation propagateGate(GateKind kind, const std::vector<std::optional<bool>>& inputs,
                              std::optional<bool> output) {
    const bool unary = kind == GateKind::Not || kind == GateKind::Buf;
    const bool parity = kind == GateKind::Xor || kind == GateKind::Xnor;
    if (inputs.empty() || (unary && inputs.size() != 1) || (parity && inputs.size() < 2)) {
        throw std::invalid_argument("gate arity does not match its kind");
    }
    std::vector<std::optional<bool>> initial = inputs;
    initial.push_back(output);
    Pins pins(std::move(initial));
    GatePropagation result;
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
            result.conflict = true;
            return result;
        }
        if (!pins.changed) {
            result.pins = std::move(pins.values);
            return result;
        }
    }
}

}  // namespace satrar::solver
