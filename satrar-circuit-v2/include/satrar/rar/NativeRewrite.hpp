#pragma once

#include "satrar/aig/Circuit.hpp"
#include "satrar/rar/Alternative.hpp"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace satrar::rar {

/// Read-only indices shared by all candidate patches of one native BENCH revision.
class NativeRewriteIndex {
public:
    explicit NativeRewriteIndex(const aig::Circuit& circuit);

    struct References {
        int total = 0;
        int inverted = 0;
    };

    [[nodiscard]] int gateCount() const noexcept { return gates_; }
    [[nodiscard]] int references(aig::NodeId id) const { return refs_.at(id).total; }
    [[nodiscard]] bool live(aig::NodeId id) const { return live_.at(id); }
    [[nodiscard]] const std::string& name(aig::NodeId id) const { return names_.at(id); }

private:
    friend class NativeRewrite;
    const aig::Circuit& circuit_;
    std::vector<References> refs_;
    std::vector<std::vector<std::size_t>> outputs_;
    std::vector<std::vector<std::string>> ports_;
    std::vector<std::string> names_;
    std::unordered_set<std::string> usedNames_;
    std::vector<bool> live_;
    std::uint32_t maxVar_ = 0;
    int gates_ = 0;
};

/// Sparse addition/removal overlay. Only selected overlays are materialized for ABC.
class NativeRewrite {
public:
    explicit NativeRewrite(const NativeRewriteIndex& index);

    void add(const Alternative& alternative, bool absorbIntoDominator = false);
    void remove(analysis::PinFault target);

    [[nodiscard]] int gateCount() const noexcept { return gates_; }
    [[nodiscard]] std::size_t addedGateCount() const noexcept { return addedNames_.size(); }
    [[nodiscard]] aig::Circuit materialize() const;
    [[nodiscard]] std::vector<std::uint32_t> affectedVariables() const;
    [[nodiscard]] std::vector<std::uint32_t> triggerVariables() const;
    [[nodiscard]] std::vector<std::string> removedGates() const;
    [[nodiscard]] std::size_t newlySingleUseGates() const;
    [[nodiscard]] int maxUnlockedMffc(int cap = 16) const;

private:
    struct Gate {
        aig::GateKind kind;
        std::vector<aig::Literal> inputs;
    };

    [[nodiscard]] aig::NodeId driver(aig::Literal literal) const;
    [[nodiscard]] std::uint32_t variable(aig::NodeId id) const;
    [[nodiscard]] const std::string& name(aig::NodeId id) const;
    [[nodiscard]] Gate gate(aig::NodeId id) const;
    [[nodiscard]] aig::Literal output(std::size_t port) const;
    [[nodiscard]] bool aliases(aig::Literal literal, const std::string& name) const;
    void enqueue(aig::NodeId id);
    void adjust(aig::Literal edge, int delta);
    void update(aig::NodeId id, Gate value);
    void replaceUses(aig::NodeId source, aig::Literal replacement, aig::NodeId excluded = aig::kInvalidNodeId);
    [[nodiscard]] aig::Literal append(aig::GateKind kind, std::vector<aig::Literal> inputs);
    void drop(aig::NodeId id);
    void fold(aig::NodeId id);

    const NativeRewriteIndex& index_;
    std::unordered_map<aig::NodeId, Gate> changed_;
    std::unordered_set<aig::NodeId> removed_;
    std::unordered_map<aig::NodeId, NativeRewriteIndex::References> refs_;
    std::unordered_map<aig::NodeId, std::vector<aig::WireRef>> users_;
    std::unordered_map<aig::NodeId, std::vector<std::size_t>> outputUsers_;
    std::unordered_map<std::size_t, aig::Literal> outputs_;
    std::vector<std::string> addedNames_;
    std::vector<aig::NodeId> pending_;
    std::unordered_set<aig::NodeId> queued_;
    int gates_;
};

}  // namespace satrar::rar
