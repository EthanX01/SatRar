#pragma once

#include "satrar/aig/GateKind.hpp"
#include "satrar/aig/Literal.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace satrar::aig {

using NodeId = std::uint32_t;
constexpr NodeId kInvalidNodeId = UINT32_MAX;

enum class NodeKind { Constant, PrimaryInput, And, Logic };

struct AndInputs {
    Literal left;
    Literal right;
};

struct GateInputs {
    GateKind kind = GateKind::And;
    std::vector<Literal> inputs;
};

struct Node {
    NodeKind kind = NodeKind::Constant;
    std::uint32_t aagVar = 0;  /// 0 for const nodes; else AIGER variable index
    std::optional<std::string> symbol;
    std::variant<std::monostate, AndInputs, GateInputs> data;

    [[nodiscard]] bool isConstant() const noexcept { return kind == NodeKind::Constant; }
    [[nodiscard]] bool isPrimaryInput() const noexcept { return kind == NodeKind::PrimaryInput; }
    [[nodiscard]] bool isAnd() const noexcept { return kind == NodeKind::And; }
    [[nodiscard]] bool isLogic() const noexcept { return kind == NodeKind::And || kind == NodeKind::Logic; }

    [[nodiscard]] const AndInputs& andInputs() const { return std::get<AndInputs>(data); }

    [[nodiscard]] GateKind gateKind() const {
        if (kind == NodeKind::And) {
            return GateKind::And;
        }
        return std::get<GateInputs>(data).kind;
    }

    [[nodiscard]] std::vector<Literal> inputLiterals() const {
        if (kind == NodeKind::And) {
            const auto& in = andInputs();
            return {in.left, in.right};
        }
        return std::get<GateInputs>(data).inputs;
    }
};

}  // namespace satrar::aig