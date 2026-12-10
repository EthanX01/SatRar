#include "satrar/analysis/FaultContext.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <unordered_set>

namespace satrar::analysis {
namespace {

/// Value a side input must take for a fault on another input to reach this gate's output.
/// XOR and XNOR propagate a change for every side-input value, so they add no requirement.
std::optional<aig::Literal> sideInputRequirement(aig::GateKind kind, aig::Literal edge) {
    switch (kind) {
        case aig::GateKind::And:
        case aig::GateKind::Nand:
        case aig::GateKind::Not:
        case aig::GateKind::Buf:
            return edge;
        case aig::GateKind::Or:
        case aig::GateKind::Nor:
            return ~edge;
        case aig::GateKind::Xor:
        case aig::GateKind::Xnor:
            return std::nullopt;
    }
    return std::nullopt;
}

aig::Literal makeAnd(aig::Circuit& circuit, std::uint32_t& next, aig::Literal left, aig::Literal right) {
    circuit.addAndGate(++next, left, right);
    return aig::Literal::fromVariable(next);
}

aig::Literal makeGate(aig::Circuit& circuit, std::uint32_t& next, aig::GateKind kind,
                     const std::vector<aig::Literal>& inputs) {
    circuit.addLogicGate(++next, kind, inputs);
    return aig::Literal::fromVariable(next);
}

}  // namespace

FaultContext::FaultContext(aig::Circuit circuit, bool cacheDominatorProjections)
    : FaultContext(std::make_shared<FaultContextShared>(std::move(circuit)), cacheDominatorProjections) {}

FaultContext::FaultContext(std::shared_ptr<const FaultContextShared> shared, bool cacheDominatorProjections)
    : shared_(std::move(shared)), circuit_(shared_->circuit), graph_(shared_->graph), net_(shared_->net),
      session_(net_, shared_->rootSeed), cacheDominatorProjections_(cacheDominatorProjections),
      affectedStamp_(circuit_.nodes().size(), 0u),
      seenStamp_(circuit_.nodes().size(), 0u),
      targetConeStamp_(circuit_.nodes().size(), 0u),
      goodByNode_(circuit_.nodes().size(), aig::Literal(0)),
      badByNode_(circuit_.nodes().size(), aig::Literal(0)) {}

void FaultContext::markTargetFanoutCone(aig::NodeId start) const {
    if (++targetConeGen_ == 0u) {
        std::fill(targetConeStamp_.begin(), targetConeStamp_.end(), 0u);
        targetConeGen_ = 1u;
    }
    const auto stamp = targetConeGen_;
    const auto nodeCount = circuit_.nodes().size();
    std::vector<aig::NodeId> todo;
    todo.reserve(64);
    todo.push_back(start);
    while (!todo.empty()) {
        const auto id = todo.back();
        todo.pop_back();
        if (id >= nodeCount || targetConeStamp_[id] == stamp) continue;
        targetConeStamp_[id] = stamp;
        for (const auto wire : circuit_.fanoutWires(id)) {
            if (wire.destination < nodeCount && targetConeStamp_[wire.destination] != stamp) {
                todo.push_back(wire.destination);
            }
        }
    }
}

std::uint32_t FaultContext::markFanoutCone(aig::NodeId start) const {
    if (++affectedGen_ == 0u) {
        std::fill(affectedStamp_.begin(), affectedStamp_.end(), 0u);
        affectedGen_ = 1u;
    }
    const auto stamp = affectedGen_;
    const auto nodeCount = circuit_.nodes().size();
    std::vector<aig::NodeId> todo;
    todo.reserve(64);
    todo.push_back(start);
    while (!todo.empty()) {
        const auto id = todo.back();
        todo.pop_back();
        if (id >= nodeCount || affectedStamp_[id] == stamp) continue;
        affectedStamp_[id] = stamp;
        for (const auto wire : circuit_.fanoutWires(id)) {
            if (wire.destination < nodeCount && affectedStamp_[wire.destination] != stamp) {
                todo.push_back(wire.destination);
            }
        }
    }
    return stamp;
}

void FaultContext::resetSolver() {
    session_.forgetLearned();
    requirements_.clear();
    status_ = FaultStatus::NoFault;
}

void FaultContext::setPinFault(PinFault fault) { fault_ = fault; }

void FaultContext::setDominatorOutputFault(DominatorOutputFault fault) { fault_ = fault; }

void FaultContext::clearFault() {
    fault_ = std::monostate{};
    requirements_.clear();
    status_ = FaultStatus::NoFault;
    (void)session_.setAssumptions({});
}

std::optional<aig::Literal> FaultContext::excitation() const {
    if (const auto* pin = std::get_if<PinFault>(&fault_)) {
        const auto edge = circuit_.driverLiteral(pin->wire);
        return pin->stuckAt == StuckAt::One ? ~edge : edge;
    }
    if (const auto* output = std::get_if<DominatorOutputFault>(&fault_)) {
        const auto positive = aig::Literal::fromVariable(circuit_.nodes().at(output->dominatorNode).aagVar);
        return output->stuckAt == StuckAt::One ? ~positive : positive;
    }
    return std::nullopt;
}

FaultContext::Miter FaultContext::buildMiter(bool projectionOnly) const {
    Miter miter;
    const auto* pin = std::get_if<PinFault>(&fault_);
    const auto start = pin ? pin->wire.destination : std::get<DominatorOutputFault>(fault_).dominatorNode;
    const auto stuck = pin ? pin->stuckAt : std::get<DominatorOutputFault>(fault_).stuckAt;
    const auto affectedMark = markFanoutCone(start);

    const auto nodeCount = circuit_.nodes().size();
    std::vector<aig::Literal> outputs;
    for (const auto output : circuit_.primaryOutputs()) {
        if (output.isConstant()) {
            continue;
        }
        const auto id = circuit_.findNodeByAigVar(output.variable());
        if (id < nodeCount && affectedStamp_[id] == affectedMark) {
            outputs.push_back(output);
        }
    }
    if (outputs.empty()) {
        return miter;
    }
    const auto& topo = shared_->topo;
    const auto& rank = shared_->rank;
    const auto maxVar = shared_->maxVar;

    miter.circuit.addConstantNode(false);
    miter.circuit.addConstantNode(true);

    std::vector<aig::NodeId> relevant;
    std::vector<aig::NodeId> relevantPis;
    if (projectionOnly) {
        if (++seenGen_ == 0u) {
            std::fill(seenStamp_.begin(), seenStamp_.end(), 0u);
            seenGen_ = 1u;
        }
        const auto seenMark = seenGen_;
        std::vector<aig::NodeId> pending;
        pending.reserve(64);
        for (const auto edge : outputs) {
            pending.push_back(circuit_.findNodeByAigVar(edge.variable()));
        }
        while (!pending.empty()) {
            const auto id = pending.back();
            pending.pop_back();
            if (id >= nodeCount || seenStamp_[id] == seenMark) continue;
            seenStamp_[id] = seenMark;
            const auto& node = circuit_.nodes()[id];
            if (node.isPrimaryInput()) {
                relevantPis.push_back(id);
                continue;
            }
            if (!node.isLogic()) continue;
            relevant.push_back(id);
            for (const auto edge : node.inputLiterals()) {
                if (!edge.isConstant()) {
                    const auto driver = circuit_.findNodeByAigVar(edge.variable());
                    if (driver < nodeCount && seenStamp_[driver] != seenMark) pending.push_back(driver);
                }
            }
        }
        std::sort(relevant.begin(), relevant.end(), [&](auto a, auto b) { return rank[a] < rank[b]; });
        std::sort(relevantPis.begin(), relevantPis.end(), [&](auto a, auto b) { return rank[a] < rank[b]; });
    }

    const auto& piList = projectionOnly ? relevantPis : circuit_.primaryInputIds();
    miter.goodPairs.reserve(piList.size() + (projectionOnly ? relevant.size() : topo.size()));
    for (const auto id : piList) {
        const auto& node = circuit_.nodes()[id];
        miter.circuit.addPrimaryInput(node.aagVar, node.symbol);
        const auto lit = aig::Literal::fromVariable(node.aagVar);
        goodByNode_[id] = lit;
        badByNode_[id] = lit;
        miter.goodPairs.emplace_back(node.aagVar, lit);
        if (!projectionOnly) {
            miter.goodOf.emplace(node.aagVar, lit);
        }
    }

    auto edgeLit = [&](aig::Literal edge, bool faulty) {
        if (edge.isConstant()) {
            return edge;
        }
        const auto id = circuit_.findNodeByAigVar(edge.variable());
        if (id >= nodeCount) {
            return aig::Literal(0);
        }
        const auto base = faulty ? badByNode_[id] : goodByNode_[id];
        return edge.inverted() ? ~base : base;
    };
    auto next = maxVar;
    std::vector<aig::Literal> goodInputs;
    std::vector<aig::Literal> badInputs;
    for (const auto id : projectionOnly ? relevant : topo) {
        if (!circuit_.nodes()[id].isLogic()) {
            continue;
        }
        const auto& node = circuit_.nodes()[id];
        const auto inputs = node.inputLiterals();
        goodInputs.clear();
        goodInputs.reserve(inputs.size());
        for (const auto edge : inputs) {
            goodInputs.push_back(edgeLit(edge, false));
        }
        const auto good = makeGate(miter.circuit, next, node.gateKind(), goodInputs);
        goodByNode_[id] = good;
        miter.goodPairs.emplace_back(node.aagVar, good);
        if (!projectionOnly) {
            miter.goodOf[node.aagVar] = good;
        }
        if (affectedStamp_[id] != affectedMark) {
            badByNode_[id] = good;
            continue;
        }
        if (!pin && id == start) {
            badByNode_[id] = aig::Literal(static_cast<std::uint32_t>(stuck));
            continue;
        }
        badInputs.clear();
        badInputs.reserve(inputs.size());
        for (std::size_t input = 0; input < inputs.size(); ++input) {
            if (pin && id == start && input == pin->wire.inputPin) {
                badInputs.push_back(aig::Literal(static_cast<std::uint32_t>(stuck)));
            } else {
                badInputs.push_back(edgeLit(inputs[input], true));
            }
        }
        badByNode_[id] = makeGate(miter.circuit, next, node.gateKind(), badInputs);
    }

    std::vector<aig::Literal> diffs;
    diffs.reserve(outputs.size());
    for (const auto output : outputs) {
        const auto a = edgeLit(output, false);
        const auto b = edgeLit(output, true);
        const auto left = makeAnd(miter.circuit, next, a, ~b);
        const auto right = makeAnd(miter.circuit, next, ~a, b);
        diffs.push_back(~makeAnd(miter.circuit, next, ~left, ~right));
    }
    auto any = diffs.front();
    for (std::size_t i = 1; i < diffs.size(); ++i) {
        any = ~makeAnd(miter.circuit, next, ~any, ~diffs[i]);
    }
    miter.detect = any;
    miter.observable = true;
    miter.circuit.addPrimaryOutput(any);
    if (!projectionOnly) {
        miter.circuit.validate();
    }
    return miter;
}

FaultContext::Projection FaultContext::project(const Miter& miter) const {
    if (!miter.observable) {
        return std::nullopt;
    }
    const solver::GateNet net(miter.circuit);
    solver::SolverSession exact(net);
    if (exact.setAssumptions({miter.detect}) == solver::QueryState::Conflict) {
        return std::nullopt;
    }
    std::vector<aig::Literal> projected;
    for (const auto& [var, good] : miter.goodPairs) {
        const auto value = exact.value(good);
        if (!value) {
            continue;
        }
        projected.push_back(*value ? aig::Literal::fromVariable(var) : ~aig::Literal::fromVariable(var));
    }
    return projected;
}

bool FaultContext::appendProjection() {
    const auto apply = [&](const Projection& projection) {
        if (!projection) return false;
        requirements_.insert(requirements_.end(), projection->begin(), projection->end());
        return true;
    };
    const auto* output = cacheDominatorProjections_ ? std::get_if<DominatorOutputFault>(&fault_) : nullptr;
    const auto key = output ? 2 * std::uint64_t{output->dominatorNode} + static_cast<std::uint64_t>(output->stuckAt)
                            : std::uint64_t{0};
    if (output) {
        const auto cached = dominatorProjections_.find(key);
        if (cached != dominatorProjections_.end()) {
            ++profile_.projectionCacheHits;
            return apply(cached->second);
        }
    }

    ++profile_.projections;
    auto projection = project(buildMiter(true));
    const bool consistent = apply(projection);
    // Bound the total stored literals and entries on large revisions.
    constexpr std::size_t maxCacheSize = 65536;
    const auto size = 1 + (projection ? projection->size() : 0);
    if (output && size <= maxCacheSize - projectionCacheSize_) {
        dominatorProjections_.emplace(key, std::move(projection));
        projectionCacheSize_ += size;
    }
    return consistent;
}

bool FaultContext::prepareAndApplyFaultAssumptions(const std::vector<aig::Literal>& extra) {
    requirements_.clear();
    status_ = FaultStatus::NoFault;
    const auto excite = excitation();
    if (!excite) {
        (void)session_.setAssumptions({});
        return true;
    }
    const auto* pin = std::get_if<PinFault>(&fault_);
    const auto* domFault = std::get_if<DominatorOutputFault>(&fault_);
    bool reconvergent = false;

    // Single-revision per-worker cache of clean dominator requirements (never caches solver trail).
    const bool useDomReqCache = cacheDominatorProjections_ && domFault != nullptr;
    const std::uint64_t domKey =
        domFault ? (static_cast<std::uint64_t>(domFault->dominatorNode) << 1u) |
                       static_cast<std::uint64_t>(domFault->stuckAt)
                 : 0u;
    bool reqHit = false;
    if (useDomReqCache) {
        if (const auto it = dominatorReqCache_.find(domKey); it != dominatorReqCache_.end()) {
            reqHit = true;
            ++profile_.computations;
            if (it->second.reconvergent) {
                ++profile_.projectionCacheHits;
            }
            if (!it->second.consistent) {
                status_ = FaultStatus::Conflict;
                return false;
            }
            reconvergent = it->second.reconvergent;
            requirements_ = it->second.requirements;
        }
    }

    if (!reqHit) {
        const auto start = pin ? pin->wire.destination : domFault->dominatorNode;
        const auto dominators = graph_.outputPostdominators(start);
        if (dominators.empty()) {
            status_ = FaultStatus::Conflict;
            if (useDomReqCache) {
                dominatorReqCache_.emplace(domKey, CachedDomReq{false, false, {}});
            }
            return false;
        }
        const auto nodeCount = circuit_.nodes().size();
        const auto affectedMark = markFanoutCone(start);
        std::vector<aig::Literal> unaffected;
        for (auto it = dominators.rbegin(); it != dominators.rend(); ++it) {
            const auto gate = *it;
            if (!pin && gate == start) {
                continue;
            }
            unaffected.clear();
            std::size_t changedCount = 0;
            for (const auto wire : circuit_.faninWires(gate)) {
                const auto edge = circuit_.driverLiteral(wire);
                bool changed = false;
                if (pin && gate == start) {
                    changed = wire == pin->wire;
                } else if (!edge.isConstant()) {
                    const auto driver = circuit_.findNodeByAigVar(edge.variable());
                    changed = driver < nodeCount && affectedStamp_[driver] == affectedMark;
                }
                if (changed) {
                    ++changedCount;
                } else {
                    unaffected.push_back(edge);
                }
            }
            const auto kind = circuit_.nodes()[gate].gateKind();
            if (changedCount != 1) {
                reconvergent = true;
                ++profile_.multiAffectedGates;
                if (kind == aig::GateKind::Xor || kind == aig::GateKind::Xnor) {
                    ++profile_.multiAffectedXor;
                }
            } else {
                if (kind == aig::GateKind::Not || kind == aig::GateKind::Buf) {
                    ++profile_.singleAffectedUnary;
                } else if (unaffected.size() >= 2) {
                    ++profile_.singleAffectedNary;
                }
            }
            if (kind != aig::GateKind::Xor && kind != aig::GateKind::Xnor) {
                for (const auto edge : unaffected) {
                    if (const auto required = sideInputRequirement(kind, edge)) {
                        requirements_.push_back(*required);
                    }
                }
            }
        }
        requirements_.push_back(*excite);
        ++profile_.computations;
        if (!reconvergent) {
            ++profile_.projectionSkipped;
        } else {
            const auto began = std::chrono::steady_clock::now();
            const bool consistent = appendProjection();
            profile_.projectionSeconds +=
                std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            if (!consistent) {
                status_ = FaultStatus::Conflict;
                if (useDomReqCache) {
                    dominatorReqCache_.emplace(domKey, CachedDomReq{false, true, {}});
                }
                return false;
            }
        }
        if (useDomReqCache) {
            dominatorReqCache_.emplace(domKey, CachedDomReq{true, reconvergent, requirements_});
        }
    }

    const auto began = std::chrono::steady_clock::now();
    solver::QueryState state = solver::QueryState::Open;
    if (extra.empty()) {
        state = session_.setAssumptions(requirements_);
    } else {
        auto assumptions = requirements_;
        assumptions.insert(assumptions.end(), extra.begin(), extra.end());
        state = session_.setAssumptions(assumptions);
    }
    profile_.propagationSeconds +=
        std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    if (state == solver::QueryState::Conflict) {
        status_ = FaultStatus::Conflict;
        return false;
    }
    status_ = reconvergent ? FaultStatus::NeedsExactTest : FaultStatus::Consistent;
    return true;
}

MandatoryAssignments FaultContext::computeMandatoryAssignments(const std::vector<aig::Literal>& extra) {
    if (!prepareAndApplyFaultAssumptions(extra)) {
        return {};
    }
    return snapshot();
}

MandatoryAssignments FaultContext::snapshot() const {
    MandatoryAssignments ma;
    for (const auto lit : session_.trail()) {
        ma.add(lit, session_.level(lit), !session_.isDecision(lit));
    }
    return ma;
}

ExactAnswer FaultContext::solveDetection(const std::vector<aig::Literal>& extra, solver::Budget& budget,
                                         bool cdcl) const {
    ExactAnswer answer;
    const auto miter = buildMiter();
    if (!miter.observable) {
        answer.state = solver::SolveState::Unsat;
        answer.redundantFault = true;
        answer.reason = "unobservable";
        return answer;
    }
    std::vector<aig::Literal> assumptions{miter.detect};
    for (const auto lit : extra) {
        if (lit.isConstant()) {
            assumptions.push_back(lit);
            continue;
        }
        const auto it = miter.goodOf.find(lit.variable());
        if (it == miter.goodOf.end()) {
            throw std::invalid_argument("good view has no signal for AIG variable " +
                                        std::to_string(lit.variable()));
        }
        assumptions.push_back(lit.inverted() ? ~it->second : it->second);
    }
    const solver::GateNet net(miter.circuit);
    solver::SolverSession exact(net);
    exact.setCdcl(cdcl);
    const auto solved = exact.solve(assumptions, budget);
    answer.state = solved.state;
    answer.reason = solved.reason;
    answer.primaryInputs = solved.primaryInputs;
    answer.redundantFault = extra.empty() && solved.state == solver::SolveState::Unsat;
    return answer;
}

ExactAnswer FaultContext::checkMandatory(aig::Literal lit, solver::Budget& budget, bool cdcl) const {
    auto base = solveDetection({}, budget, cdcl);
    if (base.state == solver::SolveState::Unsat) {
        base.redundantFault = true;
        base.mandatory = false;
        return base;
    }
    if (base.state != solver::SolveState::Sat) {
        return base;
    }
    auto blocked = solveDetection({~lit}, budget, cdcl);
    blocked.mandatory = blocked.state == solver::SolveState::Unsat;
    blocked.redundantFault = false;
    return blocked;
}

}  // namespace satrar::analysis
