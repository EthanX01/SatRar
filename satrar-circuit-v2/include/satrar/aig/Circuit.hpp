#pragma once

#include "satrar/aig/Literal.hpp"
#include "satrar/aig/Node.hpp"
#include "satrar/aig/WireRef.hpp"

#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace satrar::aig {

struct CircuitStats {
    std::size_t primaryInputs = 0;
    std::size_t primaryOutputs = 0;
    std::size_t andGates = 0;
    std::size_t logicGates = 0;
    /// Indexed by GateKind. andGates counts only two-input AND nodes; gatesByKind counts every gate.
    std::array<std::size_t, 8> gatesByKind{};
    std::size_t flipFlops = 0;
    std::size_t wires = 0;
    std::uint32_t maxAigVar = 0;

    [[nodiscard]] std::size_t gateCount() const noexcept {
        std::size_t total = 0;
        for (const auto count : gatesByKind) total += count;
        return total;
    }
};

/// Original BENCH ports. PO indexes stay aligned when a rewrite preserves output order.
struct BenchOutput {
    std::string name;
    std::size_t poIndex = 0;
};

struct BenchFlipFlop {
    std::string q;
    std::string d;
    std::size_t dPoIndex = 0;
};

struct BenchBoundary {
    std::vector<std::string> inputs;
    std::vector<BenchOutput> outputs;
    std::vector<BenchFlipFlop> flipFlops;
};

class Circuit {
public:
    Circuit() = default;

    [[nodiscard]] bool empty() const noexcept { return nodes_.empty(); }

    [[nodiscard]] const std::vector<Node>& nodes() const noexcept { return nodes_; }
    [[nodiscard]] const std::vector<NodeId>& primaryInputIds() const noexcept { return primaryInputIds_; }
    [[nodiscard]] const std::vector<Literal>& primaryOutputs() const noexcept { return primaryOutputs_; }
    [[nodiscard]] const std::vector<std::optional<std::string>>& outputSymbols() const noexcept { return outputSymbols_; }
    [[nodiscard]] const std::vector<WireRef>& faninWires(NodeId id) const;
    [[nodiscard]] const std::vector<WireRef>& fanoutWires(NodeId id) const;
    [[nodiscard]] std::optional<std::string> comment() const noexcept { return comment_; }
    [[nodiscard]] const BenchBoundary& benchBoundary() const noexcept { return boundary_; }

    NodeId constFalseId() const noexcept { return constFalseId_; }
    NodeId constTrueId() const noexcept { return constTrueId_; }

    [[nodiscard]] NodeId findNodeByAigVar(std::uint32_t aigVar) const;
    [[nodiscard]] Literal driverLiteral(WireRef wire) const;

    void validate() const;
    [[nodiscard]] std::vector<NodeId> topologicalOrder() const;
    [[nodiscard]] CircuitStats stats() const;
    [[nodiscard]] Circuit clone() const;
    [[nodiscard]] std::vector<bool> evaluate(const std::vector<bool>& primaryInputValues) const;

    /// Replace one gate input and rebuild the fanin/fanout index.
    void replaceFanin(NodeId gateId, std::uint8_t pin, Literal lit);
    void replaceAndFanin(NodeId andId, std::uint8_t pin, Literal lit);

    /// AND-inverter circuit with the same primary inputs, outputs, and function.
    [[nodiscard]] Circuit strashToAig() const;

    /// Replace every use of positive/negative literal of \p oldAigVar with \p replacement (PO + AND inputs).
    void substituteAigVar(std::uint32_t oldAigVar, Literal replacement,
                          NodeId except = kInvalidNodeId);

    // Builder API (parser / tests)
    void reserveNodes(std::size_t count);
    NodeId addConstantNode(bool value);
    NodeId addPrimaryInput(std::uint32_t aigVar, std::optional<std::string> symbol = std::nullopt);
    NodeId addAndGate(std::uint32_t aigVar, Literal left, Literal right);
    NodeId addLogicGate(std::uint32_t aigVar, GateKind kind, std::vector<Literal> inputs);
    NodeId addLogicGateDeferred(std::uint32_t aigVar, GateKind kind, std::vector<Literal> inputs);
    void addPrimaryOutput(Literal lit, std::optional<std::string> symbol = std::nullopt);
    void setInputSymbol(std::size_t index, std::string symbol);
    void setOutputSymbol(std::size_t index, std::string symbol);
    void setComment(std::string c);
    void setFlipFlopCount(std::size_t count) noexcept { flipFlops_ = count; }
    void setNodeSymbol(NodeId id, std::string symbol);
    void setBenchBoundary(BenchBoundary boundary);
    /// Copy port order and any surviving net names after a rewrite.
    void copyInterfaceFrom(const Circuit& source);
    /// Resolve forward references after building a circuit in batches.
    void rebuildFaninFanout();

private:
    std::vector<Node> nodes_;
    std::vector<NodeId> primaryInputIds_;
    std::vector<Literal> primaryOutputs_;
    std::vector<std::optional<std::string>> outputSymbols_;
    std::unordered_map<std::uint32_t, NodeId> aigVarToNode_;
    std::vector<NodeId> denseVarToNode_;
    std::vector<std::vector<WireRef>> faninByNode_;
    std::vector<std::vector<WireRef>> fanoutByNode_;
    NodeId constFalseId_ = kInvalidNodeId;
    NodeId constTrueId_ = kInvalidNodeId;
    std::optional<std::string> comment_;
    std::size_t flipFlops_ = 0;
    BenchBoundary boundary_;

    static constexpr std::uint32_t kDenseVarLimit = 1u << 21;
    [[nodiscard]] bool hasAigVar(std::uint32_t aigVar) const noexcept;
    void registerAigVar(std::uint32_t aigVar, NodeId id);
    [[nodiscard]] NodeId resolveDriverNode(Literal lit) const;
};

}  // namespace satrar::aig
