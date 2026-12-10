#pragma once

#include "satrar/analysis/Fault.hpp"
#include "satrar/analysis/GraphAnalysis.hpp"
#include "satrar/analysis/MandatoryAssignments.hpp"
#include "satrar/solver/GateNet.hpp"
#include "satrar/solver/SolverSession.hpp"

#include <memory>
#include <unordered_map>
#include <variant>

namespace satrar::analysis {

/// Immutable per-revision structures shared lock-free across worker FaultContexts.
struct FaultContextShared {
    aig::Circuit circuit;
    std::vector<aig::NodeId> topo;
    GraphAnalysis graph;
    solver::GateNet net;
    solver::SolverSession::RootSeed rootSeed;
    std::vector<std::size_t> rank;
    std::uint32_t maxVar = 0;

    explicit FaultContextShared(aig::Circuit c, std::vector<aig::NodeId> precomputedTopo = {})
        : circuit(std::move(c)),
          topo(precomputedTopo.empty() ? circuit.topologicalOrder() : std::move(precomputedTopo)),
          graph(circuit),
          net(circuit, topo),
          rootSeed(solver::SolverSession::computeRootSeed(net)),
          rank(circuit.nodes().size(), 0) {
        for (std::size_t i = 0; i < topo.size(); ++i) {
            rank[topo[i]] = i;
            maxVar = std::max(maxVar, circuit.nodes()[topo[i]].aagVar);
        }
        graph.precomputePostdominators(topo);
    }
};

enum class FaultStatus { Consistent, Conflict, NeedsExactTest, NoFault };

struct FaultProfile {
    double projectionSeconds = 0;
    double propagationSeconds = 0;
    std::size_t projections = 0;
    std::size_t projectionCacheHits = 0;
    std::size_t computations = 0;
    std::size_t singleAffectedNary = 0;
    std::size_t singleAffectedUnary = 0;
    std::size_t multiAffectedGates = 0;
    std::size_t multiAffectedXor = 0;
    std::size_t projectionSkipped = 0;
};

struct ExactAnswer {
    solver::SolveState state = solver::SolveState::Unknown;
    std::vector<bool> primaryInputs;
    std::string reason;
    bool redundantFault = false;
    bool mandatory = false;
};

/// Gate-native fault context. Good-circuit BCP runs on the shared session.
/// Reconvergent faults build a separate good/faulty miter and project D_f=1.
class FaultContext {
public:
    explicit FaultContext(aig::Circuit circuit, bool cacheDominatorProjections = false);
    explicit FaultContext(std::shared_ptr<const FaultContextShared> shared, bool cacheDominatorProjections = false);

    void resetSolver();
    void setPinFault(PinFault fault);
    void setDominatorOutputFault(DominatorOutputFault fault);
    void clearFault();

    [[nodiscard]] const std::shared_ptr<const FaultContextShared>& shared() const noexcept { return shared_; }
    [[nodiscard]] const aig::Circuit& circuit() const noexcept { return circuit_; }
    [[nodiscard]] const GraphAnalysis& graph() const noexcept { return graph_; }
    [[nodiscard]] const solver::GateNet& net() const noexcept { return net_; }
    [[nodiscard]] solver::SolverSession& session() noexcept { return session_; }
    [[nodiscard]] FaultStatus status() const noexcept { return status_; }
    [[nodiscard]] const FaultProfile& profile() const noexcept { return profile_; }
    void resetProfile() noexcept { profile_ = {}; }
    [[nodiscard]] const std::vector<aig::Literal>& requirements() const noexcept { return requirements_; }

    [[nodiscard]] MandatoryAssignments computeMandatoryAssignments(
        const std::vector<aig::Literal>& extra = {});
    /// Prepare requirements and apply session_.setAssumptions() without building a MandatoryAssignments snapshot.
    /// Returns true iff consistent (status_ != Conflict).
    [[nodiscard]] bool prepareAndApplyFaultAssumptions(const std::vector<aig::Literal>& extra = {});
    [[nodiscard]] MandatoryAssignments snapshot() const;
    void markTargetFanoutCone(aig::NodeId start) const;
    [[nodiscard]] bool inTargetFanoutCone(aig::NodeId id) const noexcept {
        return id < targetConeStamp_.size() && targetConeStamp_[id] == targetConeGen_;
    }

    /// Exact detection on the native miter. Extra literals are good-circuit assumptions.
    [[nodiscard]] ExactAnswer solveDetection(const std::vector<aig::Literal>& extra, solver::Budget& budget,
                                             bool cdcl) const;
    /// UNSAT(D_f) is a redundant fault. UNSAT(D_f and not lit) means lit is mandatory.
    [[nodiscard]] ExactAnswer checkMandatory(aig::Literal lit, solver::Budget& budget, bool cdcl) const;

private:
    using Projection = std::optional<std::vector<aig::Literal>>;

    struct Miter {
        aig::Circuit circuit;
        aig::Literal detect = aig::Literal(0);
        std::unordered_map<std::uint32_t, aig::Literal> goodOf;
        std::vector<std::pair<std::uint32_t, aig::Literal>> goodPairs;
        bool observable = false;
    };

    std::shared_ptr<const FaultContextShared> shared_;
    const aig::Circuit& circuit_;
    const GraphAnalysis& graph_;
    const solver::GateNet& net_;
    solver::SolverSession session_;
    std::variant<std::monostate, PinFault, DominatorOutputFault> fault_;
    std::vector<aig::Literal> requirements_;
    FaultStatus status_ = FaultStatus::NoFault;
    FaultProfile profile_;
    bool cacheDominatorProjections_;
    // This context owns one circuit revision. Cache only projection literals, dominator requirements, and conflicts.
    std::unordered_map<std::uint64_t, Projection> dominatorProjections_;
    std::size_t projectionCacheSize_ = 0;
    struct CachedDomReq {
        bool consistent = false;
        bool reconvergent = false;
        std::vector<aig::Literal> requirements;
    };
    std::unordered_map<std::uint64_t, CachedDomReq> dominatorReqCache_;
    mutable std::vector<std::uint32_t> affectedStamp_;
    mutable std::uint32_t affectedGen_ = 0;
    mutable std::vector<std::uint32_t> seenStamp_;
    mutable std::uint32_t seenGen_ = 0;
    mutable std::vector<std::uint32_t> targetConeStamp_;
    mutable std::uint32_t targetConeGen_ = 0;
    mutable std::vector<aig::Literal> goodByNode_;
    mutable std::vector<aig::Literal> badByNode_;

    [[nodiscard]] std::uint32_t markFanoutCone(aig::NodeId start) const;
    [[nodiscard]] std::optional<aig::Literal> excitation() const;
    [[nodiscard]] Miter buildMiter(bool projectionOnly = false) const;
    [[nodiscard]] Projection project(const Miter& miter) const;
    [[nodiscard]] bool appendProjection();
};

}  // namespace satrar::analysis
