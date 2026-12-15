#pragma once

#include "satrar/analysis/CircuitSim.hpp"
#include "satrar/analysis/FaultContext.hpp"
#include "satrar/rar/Alternative.hpp"

#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace satrar::rar {

enum class SatRarMode {
    TwoWayRarL0,
    TwoWayRarL1,
    TwoWayRarL2,
    SrarWire,
    SrarGate,
    SrarSubCircuit,
};

struct GateSearchOpportunity {
    aig::NodeId attachment = aig::kInvalidNodeId;
    std::size_t roots = 0;
    std::size_t signaledRoots = 0;
    int shallowGain = 0;
};

/// Budgeted shallow search for SrarGate. Callbacks enable optional deeper probes in the same context.
struct TieredGateSearch {
    std::function<int(const Alternative&)> gain;
    std::function<std::size_t(const GateSearchOpportunity&)> promote;
    std::function<void(const GateSearchOpportunity&, int, double, bool)> observe;
    std::size_t shallowTrials = 48;
    std::size_t trialsPerRoot = 12;
};

struct SatRarOptions {
    SatRarMode mode = SatRarMode::TwoWayRarL0;
    bool enableLearning = true;
    bool enableImplicationFilter = true;
    bool excludeTargetDirectReceiverGates = false;
    /// Also search dominator stuck-at-1 faults (OR-wrapper / NAND-absorption dual of dominator sa0).
    bool includeDominatorSa1 = false;
    /// When includeDominatorSa1 is true, only probe the dominator polarity that natively absorbs
    /// without adding a wrapper gate (sa1 for NAND/OR, sa0 for AND/NOR, both for NOT/BUF).
    bool preferNativeDominatorPolarity = false;
    unsigned maxDecisionDepth = 2;
    std::size_t maxTrials = 20000;
    std::function<void(const std::string&)> trace;
    std::function<bool()> cancelled;
    std::optional<TieredGateSearch> tieredGateSearch;
    /// Optional read-only combinational bit-parallel simulator for sound 1-literal wire trial pruning.
    const analysis::CircuitSim* sim = nullptr;
    /// Bounded 2-literal GateAlternative probes per (dominator, polarity) in SrarWire mode (0 disables).
    /// Uses 512-bit CircuitSim pair mask `domSimMask & val(l1) & val(l2) == 0` as a sound pre-filter.
    std::size_t maxPairProbes = 0;
    /// Optional read-only single-revision AIG strash map (packed(la, lb) -> existing NodeId) to prioritize
    /// 2-literal pair probes that reuse an existing AND gate (costing 1 AND instead of 2).
    const std::unordered_map<std::uint64_t, aig::NodeId>* strashMap = nullptr;
    /// Harvest up to 2 partial PI witness assignments per run() from non-conflicting BCP probes into CexPatternBank.
    bool collectCex = false;
};

struct RedundancyEvent {
    enum class Kind { Target, Dominator };
    Kind kind = Kind::Target;
    aig::NodeId node = aig::kInvalidNodeId;
};

struct SatRarStatistics {
    std::size_t trials = 0;
    std::size_t learned = 0;
    std::size_t learnedUnits = 0;
    std::vector<std::vector<std::uint32_t>> learnedClauses;
    std::size_t filtered = 0;
    std::size_t simFiltered = 0;
    bool limitReached = false;
    bool targetConflict = false;
    std::size_t redundantDominators = 0;
    std::vector<RedundancyEvent> redundancy;
    std::size_t subProbes = 0;
    std::size_t subReductions = 0;
    std::size_t subCandidates = 0;
    std::size_t pairProbes = 0;
    std::size_t pairCandidates = 0;
    std::size_t pairStrashHits = 0;
    unsigned maxDepth = 0;
    std::string limitStep;
    std::string limitScope;
    double profileProjection = 0;
    double profileSetup = 0;
    double profileTrials = 0;
    double profileCanonical = 0;
    double profileShallow = 0;
    double profileDeep = 0;
    std::size_t shallowTrials = 0;
    std::size_t deepTrials = 0;
    std::size_t promotedRoots = 0;
    std::size_t shallowCutoffs = 0;
    std::vector<std::size_t> deepAlternativeIndices;
    std::size_t incidentGateVisits = 0;
    std::size_t learnedClauseVisits = 0;
    /// Partial PI assignments harvested from non-conflicting BCP probes for CEX-guided simulation refinement.
    std::vector<std::vector<std::pair<std::uint32_t, bool>>> cexSamples;
};

[[nodiscard]] std::string canonicalKey(const aig::Circuit& circuit, const Alternative& alternative);

class SatRarEngine {
public:
    explicit SatRarEngine(analysis::FaultContext& context) : context_(context) {}
    void setOptions(SatRarOptions options) { options_ = std::move(options); }
    void setPinTarget(analysis::PinFault fault) { target_ = fault; }
    [[nodiscard]] std::vector<Alternative> run();
    [[nodiscard]] const SatRarStatistics& statistics() const noexcept { return statistics_; }

private:
    analysis::FaultContext& context_;
    SatRarOptions options_;
    analysis::PinFault target_{};
    SatRarStatistics statistics_;
    std::vector<std::tuple<aig::Literal, aig::Literal, aig::Literal>> splits_;
};

}  // namespace satrar::rar
