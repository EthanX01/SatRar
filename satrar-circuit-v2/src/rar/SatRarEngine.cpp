#include "satrar/rar/SatRarEngine.hpp"

#include "satrar/solver/SolverSession.hpp"

#include <algorithm>
#include <chrono>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <type_traits>
#include <unordered_set>

namespace satrar::rar {
namespace {

using aig::Literal;
using solver::SolverSession;

bool cancelled(const SatRarOptions& options, SatRarStatistics& stats, const char* step) {
    if (!options.cancelled || !options.cancelled()) return false;
    stats.limitReached = true;
    stats.limitStep = step;
    return true;
}

bool consumeTrial(const SatRarOptions& options, SatRarStatistics& stats, const char* step) {
    if (cancelled(options, stats, step) || stats.trials >= options.maxTrials) {
        if (!stats.limitReached) {
            stats.limitReached = true;
            stats.limitStep = step;
        }
        return false;
    }
    ++stats.trials;
    return true;
}

enum class Rec { Ok, Conflict, Limited };

Rec recursiveLearn(SolverSession& prop, unsigned depth,
                   const std::vector<std::tuple<Literal, Literal, Literal>>& gates,
                   const SatRarOptions& options, SatRarStatistics& stats) {
    if (depth == 0) {
        return prop.propagate(nullptr) == solver::QueryState::Open ? Rec::Ok : Rec::Conflict;
    }
    std::vector<Literal> learned;
    for (const auto& [out, x, y] : gates) {
        if (prop.value(out) != false || prop.value(x) || prop.value(y)) {
            continue;
        }
        const auto level = prop.contextLevel();
        std::vector<Literal> intersection;
        bool feasible = false;
        bool limited = false;
        for (const auto input : {x, y}) {
            if (!consumeTrial(options, stats, "split")) {
                limited = true;
                break;
            }
            prop.newContextLevel();
            const bool opened = prop.pushAssumption(~input);
            Rec nested = Rec::Conflict;
            if (opened) {
                nested = recursiveLearn(prop, depth - 1, gates, options, stats);
            }
            if (opened && nested == Rec::Ok) {
                auto branch = prop.trail();
                const auto byRaw = [](Literal a, Literal b) { return a.raw() < b.raw(); };
                std::sort(branch.begin(), branch.end(), byRaw);
                if (!feasible) {
                    intersection = std::move(branch);
                } else {
                    std::vector<Literal> common;
                    std::set_intersection(intersection.begin(), intersection.end(), branch.begin(),
                                          branch.end(), std::back_inserter(common), byRaw);
                    intersection = std::move(common);
                }
                feasible = true;
            } else if (nested == Rec::Limited) {
                limited = true;
            }
            prop.cancelToContextLevel(level);
            if (limited) {
                break;
            }
        }
        if (limited) {
            return Rec::Limited;
        }
        if (!feasible) {
            return Rec::Conflict;
        }
        learned.insert(learned.end(), intersection.begin(), intersection.end());
    }
    std::sort(learned.begin(), learned.end(), [](Literal a, Literal b) { return a.raw() < b.raw(); });
    learned.erase(std::unique(learned.begin(), learned.end()), learned.end());
    for (const auto lit : learned) {
        if (!prop.pushAssumption(lit)) {
            return Rec::Conflict;
        }
    }
    return Rec::Ok;
}

const char* conflictEvidence(std::size_t roots) {
    return roots == 1 ? "Theorem-1" : roots == 2 ? "Corollary-2.1" : "Generalized-2.1";
}

const char* reverseEvidence(std::size_t roots) { return roots == 1 ? "Theorem-2" : "Corollary-2.2"; }

std::vector<std::uint32_t> rawsOf(const std::vector<Literal>& lits) {
    std::vector<std::uint32_t> raws;
    for (const auto lit : lits) {
        raws.push_back(lit.raw());
    }
    std::sort(raws.begin(), raws.end());
    raws.erase(std::unique(raws.begin(), raws.end()), raws.end());
    return raws;
}

}  // namespace

std::string canonicalKey(const aig::Circuit& circuit, const Alternative& alternative) {
    if (const auto* wire = std::get_if<WireAlternative>(&alternative)) {
        const auto& pin = wire->attachment.target;
        std::string out;
        out.reserve(48);
        out += std::to_string(circuit.nodes()[pin.wire.destination].aagVar);
        out.push_back(',');
        out += std::to_string(int(pin.wire.inputPin));
        out.push_back(',');
        out.push_back(pin.stuckAt == analysis::StuckAt::One ? '1' : '0');
        out.push_back(',');
        out += std::to_string(circuit.nodes()[wire->attachment.dominator].aagVar);
        out.push_back(',');
        if (wire->attachment.dominatorStuckAt == analysis::StuckAt::One) {
            out += "1:";
        }
        out += "w,";
        out += std::to_string(wire->source.raw());
        return out;
    }
    const auto& gate = std::get<GateAlternative>(alternative);
    const auto& pin = gate.attachment.target;
    std::ostringstream out;
    out << circuit.nodes().at(pin.wire.destination).aagVar << ',' << int(pin.wire.inputPin) << ','
        << (pin.stuckAt == analysis::StuckAt::One ? 1 : 0) << ','
        << circuit.nodes().at(gate.attachment.dominator).aagVar << ',';
    if (gate.attachment.dominatorStuckAt == analysis::StuckAt::One) {
        out << "1:";
    }
    auto conj = gate.conjunction;
    auto disj = gate.disjunction;
    std::sort(conj.begin(), conj.end(), [](Literal a, Literal b) { return a.raw() < b.raw(); });
    std::sort(disj.begin(), disj.end(), [](Literal a, Literal b) { return a.raw() < b.raw(); });
    out << "g";
    for (const auto lit : conj) {
        out << ',' << lit.raw();
    }
    out << '/';
    for (std::size_t i = 0; i < disj.size(); ++i) {
        out << (i ? "+" : "") << disj[i].raw();
    }
    return out.str();
}

std::vector<Alternative> SatRarEngine::run() {
    statistics_ = {};
    std::vector<Alternative> results;
    if (!target_.wire.valid()) {
        return results;
    }
    auto& prop = context_.session();
    const auto statsAtStart = prop.stats();
    const auto recordSessionVisits = [&] {
        statistics_.incidentGateVisits = prop.stats().incidentGateVisits - statsAtStart.incidentGateVisits;
        statistics_.learnedClauseVisits = prop.stats().learnedClauseVisits - statsAtStart.learnedClauseVisits;
    };
    context_.resetSolver();
    context_.resetProfile();
    const auto since = [](std::chrono::steady_clock::time_point began) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    };
    const auto& circuit = context_.circuit();
    const auto& graph = context_.graph();
    const auto trace = [&](const std::string& line) {
        if (options_.trace) {
            options_.trace(line);
        }
    };
    const unsigned depth = options_.mode == SatRarMode::TwoWayRarL2 ? 2
                           : options_.mode == SatRarMode::TwoWayRarL1 ? 1
                                                                      : 0;
    if (depth != 0 && splits_.empty()) {
        for (const auto id : circuit.topologicalOrder()) {
            const auto& node = circuit.nodes()[id];
            if (node.isAnd()) {
                splits_.emplace_back(Literal::fromVariable(node.aagVar), node.andInputs().left,
                                     node.andInputs().right);
            }
        }
        std::reverse(splits_.begin(), splits_.end());
    }
    const bool satrar = options_.mode == SatRarMode::SrarWire || options_.mode == SatRarMode::SrarGate ||
                        options_.mode == SatRarMode::SrarSubCircuit;
    const bool gateMode = options_.mode == SatRarMode::SrarGate || options_.mode == SatRarMode::SrarSubCircuit;
    const auto* tiered = options_.mode == SatRarMode::SrarGate && options_.tieredGateSearch
                             ? &*options_.tieredGateSearch
                             : nullptr;
    const bool probeDeep = tiered && tiered->promote;
    statistics_.limitScope = "target";
    context_.setPinFault(target_);
    auto targetMa = context_.computeMandatoryAssignments();
    const auto learnSnapshot = [&](analysis::MandatoryAssignments& ma) {
        if (context_.status() == analysis::FaultStatus::Conflict) {
            return false;
        }
        if (depth == 0) {
            return true;
        }
        const auto level = prop.contextLevel();
        prop.newContextLevel();
        const auto rec = recursiveLearn(prop, depth, splits_, options_, statistics_);
        if (rec == Rec::Ok) {
            ma = context_.snapshot();
        }
        prop.cancelToContextLevel(level);
        return rec != Rec::Conflict;
    };
    if (!learnSnapshot(targetMa)) {
        statistics_.targetConflict = true;
        statistics_.redundancy.push_back({RedundancyEvent::Kind::Target, target_.wire.destination});
        statistics_.profileProjection = context_.profile().projectionSeconds;
        statistics_.profileSetup = context_.profile().propagationSeconds;
        recordSessionVisits();
        context_.clearFault();
        return results;
    }

    std::optional<SolverSession> targetOracle;
    if (options_.mode == SatRarMode::SrarSubCircuit) {
        targetOracle.emplace(context_.net());
        (void)targetOracle->setAssumptions(context_.requirements());
    }
    std::unordered_set<std::uint64_t> seenWire;
    std::set<std::tuple<aig::NodeId, int, std::vector<std::uint32_t>, std::vector<std::uint32_t>>> seen;
    std::set<std::vector<std::uint32_t>> installed;
    context_.markTargetFanoutCone(target_.wire.destination);
    struct EligibleLit {
        Literal lit;
        aig::NodeId node;
    };
    std::vector<EligibleLit> eligibleTarget;
    eligibleTarget.reserve(targetMa.items().size());
    for (const auto& entry : targetMa.items()) {
        const auto lit = entry.lit;
        if (lit.isConstant()) {
            continue;
        }
        const auto node = circuit.findNodeByAigVar(lit.variable());
        if (!context_.inTargetFanoutCone(node)) {
            eligibleTarget.push_back({lit, node});
        }
    }

    for (const auto dom : graph.dominatorsForWire(target_.wire)) {
        if (cancelled(options_, statistics_, "dominator")) break;
        if (options_.excludeTargetDirectReceiverGates && dom == target_.wire.destination) {
            continue;
        }
        const auto& domNode = circuit.nodes()[dom];
        const auto domVar = domNode.aagVar;
        std::array<analysis::StuckAt, 2> domPolarities{analysis::StuckAt::Zero, analysis::StuckAt::One};
        std::size_t domPolarityCount = 1;
        if (options_.includeDominatorSa1) {
            if (options_.preferNativeDominatorPolarity) {
                const bool canAbsorb = domNode.isLogic() && domNode.inputLiterals().size() < 8;
                const auto kind = domNode.isLogic() ? domNode.gateKind() : aig::GateKind::And;
                if (canAbsorb && (kind == aig::GateKind::Nand || kind == aig::GateKind::Or)) {
                    domPolarities[0] = analysis::StuckAt::One;
                    domPolarityCount = 1;
                } else if (canAbsorb && (kind == aig::GateKind::Not || kind == aig::GateKind::Buf)) {
                    domPolarityCount = 2;
                } else {
                    domPolarities[0] = analysis::StuckAt::Zero;
                    domPolarityCount = 1;
                }
            } else {
                domPolarityCount = 2;
            }
        }
        for (std::size_t polIdx = 0; polIdx < domPolarityCount; ++polIdx) {
        const auto domStuck = domPolarities[polIdx];
        if (cancelled(options_, statistics_, "dominator")) break;
        statistics_.limitScope = "dominator:" + std::to_string(domVar);
        context_.setDominatorOutputFault({dom, domStuck});
        const bool needDomSnapshot = (depth != 0) || targetOracle.has_value();
        std::optional<analysis::MandatoryAssignments> domMaOpt;
        bool domOk = false;
        if (needDomSnapshot) {
            domMaOpt = context_.computeMandatoryAssignments();
            domOk = learnSnapshot(*domMaOpt);
        } else {
            domOk = context_.prepareAndApplyFaultAssumptions();
        }
        if (!domOk) {
            ++statistics_.redundantDominators;
            statistics_.redundancy.push_back({RedundancyEvent::Kind::Dominator, dom});
            continue;
        }
        const auto domValueOf = [&](Literal lit) -> std::optional<bool> {
            return domMaOpt ? domMaOpt->valueOf(lit) : prop.value(lit);
        };
        const auto firstAlternative = results.size();
        const auto eligible = [&](Literal lit) {
            if (lit.isConstant()) {
                return false;
            }
            return !context_.inTargetFanoutCone(circuit.findNodeByAigVar(lit.variable()));
        };
        const auto emit = [&](std::vector<Literal> operands, std::vector<Literal> choices, const char* evidence) {
            const auto began = std::chrono::steady_clock::now();
            if (operands.size() == 1 && choices.empty()) {
                const auto raw = operands.front().raw();
                const std::uint64_t wireKey =
                    (static_cast<std::uint64_t>(dom) << 33u) |
                    (static_cast<std::uint64_t>(domStuck == analysis::StuckAt::One ? 1u : 0u) << 32u) |
                    static_cast<std::uint64_t>(raw);
                statistics_.profileCanonical += since(began);
                if (!seenWire.insert(wireKey).second) {
                    return false;
                }
                trace(std::string("emit\t") + evidence);
                Attachment attach{target_, dom, evidence, domStuck};
                results.emplace_back(WireAlternative{attach, ~Literal(raw)});
                return true;
            }
            const auto lhs = rawsOf(operands);
            const auto rhs = rawsOf(choices);
            statistics_.profileCanonical += since(began);
            if (lhs.empty()) {
                return false;
            }
            if (lhs.size() == 1 && rhs.empty()) {
                const std::uint64_t wireKey =
                    (static_cast<std::uint64_t>(dom) << 33u) |
                    (static_cast<std::uint64_t>(domStuck == analysis::StuckAt::One ? 1u : 0u) << 32u) |
                    static_cast<std::uint64_t>(lhs.front());
                if (!seenWire.insert(wireKey).second) {
                    return false;
                }
                trace(std::string("emit\t") + evidence);
                Attachment attach{target_, dom, evidence, domStuck};
                results.emplace_back(WireAlternative{attach, ~Literal(lhs.front())});
                return true;
            }
            if (!seen.emplace(dom, static_cast<int>(domStuck), lhs, rhs).second) {
                return false;
            }
            trace(std::string("emit\t") + evidence);
            Attachment attach{target_, dom, evidence, domStuck};
            GateAlternative gate{attach, {}, {}};
            for (const auto raw : lhs) {
                gate.conjunction.emplace_back(raw);
            }
            for (const auto raw : rhs) {
                gate.disjunction.emplace_back(raw);
            }
            results.emplace_back(std::move(gate));
            return true;
        };

        std::vector<EligibleLit> decisions;
        decisions.reserve(eligibleTarget.size());
        for (const auto cand : eligibleTarget) {
            if (cancelled(options_, statistics_, "mandatory_assignments")) break;
            const auto dv = domValueOf(cand.lit);
            if (dv == false) {
                emit({cand.lit}, {}, "opposite-MA");
            } else if (!dv) {
                decisions.push_back(cand);
            }
        }
        if (!satrar) {
            continue;
        }

        std::vector<Literal> trial;
        std::unordered_set<std::uint32_t> filtered;
        bool baseDead = false;
        const auto trialSupport = [&](std::optional<Literal> implied) {
            const auto support = implied ? prop.decisionSupport(*implied).roots : prop.explainConflict().roots;
            std::vector<Literal> roots;
            for (const auto decision : trial) {
                if (std::find(support.begin(), support.end(), decision) != support.end()) {
                    roots.push_back(decision);
                }
            }
            return roots;
        };
        const auto install = [&](std::vector<Literal> clause) {
            auto key = rawsOf(clause);
            if (key.empty() || !installed.insert(key).second) {
                return !prop.inconsistent();
            }
            ++statistics_.learned;
            statistics_.learnedClauses.push_back(key);
            const auto before = prop.trail().size();
            const auto consistent = prop.learnNow(std::move(clause));
            if (prop.trail().size() > before) {
                statistics_.learnedUnits += prop.trail().size() - before;
                filtered.clear();
            }
            return consistent;
        };
        const auto trySubCircuit = [&] {
            if (!targetOracle) {
                return;
            }
            std::vector<Literal> choices;
            for (const auto lit : prop.trail()) {
                if (eligible(lit) && !domValueOf(lit) && !targetMa.valueOf(lit)) {
                    choices.push_back(~lit);
                }
            }
            if (choices.size() < 2) {
                return;
            }
            const auto refuted = [&](const std::vector<Literal>& values, const char* step) -> std::optional<bool> {
                if (!consumeTrial(options_, statistics_, step)) {
                    return std::nullopt;
                }
                ++statistics_.subProbes;
                const auto mark = targetOracle->contextLevel();
                targetOracle->newContextLevel();
                bool consistent = true;
                for (const auto lit : values) {
                    if (!targetOracle->pushAssumption(~lit)) {
                        consistent = false;
                        break;
                    }
                }
                targetOracle->cancelToContextLevel(mark);
                return !consistent;
            };
            const auto whole = refuted(choices, "sub_probe");
            if (!whole || !*whole) {
                return;
            }
            for (std::size_t i = choices.size(); i-- > 0;) {
                auto fewer = choices;
                fewer.erase(fewer.begin() + static_cast<std::ptrdiff_t>(i));
                const auto retry = refuted(fewer, "sub_shrink");
                if (!retry) {
                    break;
                }
                if (*retry) {
                    choices = std::move(fewer);
                    ++statistics_.subReductions;
                }
            }
            if (choices.size() < 2) {
                return;
            }
            std::set<std::uint32_t> used;
            for (const auto choice : choices) {
                for (const auto root : trialSupport(~choice)) {
                    used.insert(root.raw());
                }
            }
            std::vector<Literal> conjunction;
            for (const auto decision : trial) {
                if (used.count(decision.raw()) != 0) {
                    conjunction.push_back(decision);
                }
            }
            if (!conjunction.empty() && emit(conjunction, choices, "Theorem-3")) {
                ++statistics_.subCandidates;
            }
        };

        const unsigned maxDepth = gateMode ? std::max(1u, options_.maxDecisionDepth) : 1;
        const bool useSimFilter = !gateMode && depth == 0 && options_.sim != nullptr && !options_.sim->empty();
        analysis::CircuitSim::Mask domSimMask{};
        bool hasDomSimMask = false;
        if (useSimFilter) {
            domSimMask = options_.sim->conjunctionMask(context_.requirements());
            hasDomSimMask = analysis::CircuitSim::any(domSimMask);
        }
        struct Root {
            std::size_t position;
            std::size_t signals;
            std::size_t visits;
        };
        std::vector<Root> rootsForDepthTwo;
        bool gatheringRoots = tiered != nullptr;
        bool sliceCutoff = false;
        unsigned depthLimit = gatheringRoots ? 1u : maxDepth;
        auto stopAtTrial = options_.maxTrials;
        const auto explore = [&](auto&& self, std::size_t begin, std::size_t end) -> void {
            for (std::size_t i = begin; i < end && !statistics_.limitReached && !baseDead; ++i) {
                if (cancelled(options_, statistics_, "trial")) break;
                if (statistics_.trials >= stopAtTrial && stopAtTrial < options_.maxTrials) {
                    sliceCutoff = true;
                    break;
                }
                const auto cand = decisions[i];
                const auto lit = cand.lit;
                const bool replayRoot = tiered && !gatheringRoots && trial.empty();
                if (trial.empty() && !replayRoot && options_.enableImplicationFilter && filtered.count(lit.raw()) != 0) {
                    ++statistics_.filtered;
                    continue;
                }
                const auto known = prop.value(lit);
                if (known == true) {
                    continue;
                }
                if (known == false) {
                    trial.push_back(lit);
                    auto roots = trialSupport(~lit);
                    roots.push_back(lit);
                    if (gateMode || roots.size() == 1) {
                        emit(roots, {}, conflictEvidence(roots.size()));
                    }
                    trial.pop_back();
                    continue;
                }
                if (hasDomSimMask && trial.empty() && options_.sim->intersectsNode(domSimMask, cand.node, lit.inverted())) {
                    ++statistics_.simFiltered;
                    continue;
                }
                if (!consumeTrial(options_, statistics_, "trial")) {
                    continue;
                }
                const auto mark = prop.contextLevel();
                const auto trailStart = prop.trail().size();
                const auto visitsBefore = prop.stats().incidentGateVisits;
                prop.newContextLevel();
                trial.push_back(lit);
                statistics_.maxDepth = std::max<unsigned>(statistics_.maxDepth, static_cast<unsigned>(trial.size()));
                std::optional<std::vector<Literal>> clause;
                if (!prop.pushAssumption(lit)) {
                    auto conflictRoots = prop.explainConflict().roots;
                    std::vector<Literal> roots;
                    for (const auto decision : trial) {
                        if (std::find(conflictRoots.begin(), conflictRoots.end(), decision) != conflictRoots.end()) {
                            roots.push_back(decision);
                        }
                    }
                    if (roots.empty()) {
                        baseDead = true;
                        ++statistics_.redundantDominators;
                        statistics_.redundancy.push_back({RedundancyEvent::Kind::Dominator, dom});
                    } else if (gateMode || roots.size() == 1) {
                        emit(roots, {}, conflictEvidence(roots.size()));
                    }
                    if (options_.enableLearning) {
                        for (auto& premise : conflictRoots) {
                            premise = ~premise;
                        }
                        clause = std::move(conflictRoots);
                    }
                } else {
                    std::size_t signals = 0;
                    if (gateMode) {
                        for (std::size_t j = trailStart; j < prop.trail().size(); ++j) {
                            const auto opposite = ~prop.trail()[j];
                            if (targetMa.valueOf(opposite) == true && eligible(opposite)) {
                                ++signals;
                                auto roots = trialSupport(~opposite);
                                if (!roots.empty()) {
                                    const auto kind = reverseEvidence(roots.size());
                                    roots.push_back(opposite);
                                    emit(std::move(roots), {}, kind);
                                }
                            }
                        }
                        trySubCircuit();
                    }
                    if (trial.size() == 1 && options_.enableImplicationFilter) {
                        for (std::size_t j = trailStart; j < prop.trail().size(); ++j) {
                            const auto other = prop.trail()[j];
                            if (other != lit && targetMa.valueOf(other) == true && !prop.isDecision(other)) {
                                filtered.insert(other.raw());
                            }
                        }
                    }
                    if (options_.collectCex && options_.sim != nullptr && trial.size() == 1 &&
                        statistics_.cexSamples.size() < 2) {
                        std::vector<std::pair<std::uint32_t, bool>> piVals;
                        for (const auto tl : prop.trail()) {
                            if (tl.isConstant()) continue;
                            const auto piIdx = options_.sim->piIndexOfVar(tl.variable());
                            if (piIdx != UINT32_MAX) {
                                piVals.emplace_back(piIdx, !tl.inverted());
                            }
                        }
                        if (!piVals.empty()) {
                            statistics_.cexSamples.push_back(std::move(piVals));
                        }
                    }
                    if (probeDeep && gatheringRoots && i + 1 < decisions.size()) {
                        rootsForDepthTwo.push_back({i, signals, prop.stats().incidentGateVisits - visitsBefore});
                    }
                    if (trial.size() < depthLimit && !statistics_.limitReached) {
                        self(self, i + 1, decisions.size());
                    }
                }
                trial.pop_back();
                prop.cancelToContextLevel(mark);
                if (clause && !baseDead && !install(std::move(*clause))) {
                    baseDead = true;
                    if (trial.empty()) {
                        ++statistics_.redundantDominators;
                        statistics_.redundancy.push_back({RedundancyEvent::Kind::Dominator, dom});
                    }
                }
            }
        };
        const auto trialsStart = std::chrono::steady_clock::now();
        if (tiered) {
            stopAtTrial = statistics_.trials + std::min(tiered->shallowTrials, options_.maxTrials - statistics_.trials);
        }
        const auto firstTrial = statistics_.trials;
        explore(explore, 0, decisions.size());
        if (tiered) {
            statistics_.profileShallow += since(trialsStart);
            statistics_.shallowTrials += statistics_.trials - firstTrial;
            statistics_.shallowCutoffs += sliceCutoff;
        }
        // Bounded 512-bit sim-filtered 2-literal GateAlternative probe in SrarWire mode (keeps sim filter ON).
        if (!gateMode && depth == 0 && !baseDead && options_.maxPairProbes > 0 && hasDomSimMask &&
            !statistics_.limitReached && decisions.size() >= 2 && !cancelled(options_, statistics_, "pair_probe")) {
            struct RankedLit {
                EligibleLit cand;
                std::uint32_t pop;
            };
            std::vector<RankedLit> pool;
            pool.reserve(decisions.size());
            for (const auto cand : decisions) {
                const auto raw = cand.lit.raw();
                const std::uint64_t wireKey =
                    (static_cast<std::uint64_t>(dom) << 33u) |
                    (static_cast<std::uint64_t>(domStuck == analysis::StuckAt::One ? 1u : 0u) << 32u) |
                    static_cast<std::uint64_t>(raw);
                if (seenWire.count(wireKey) != 0) {
                    continue;
                }
                if (prop.value(cand.lit).has_value()) {
                    continue;
                }
                const auto pop = options_.sim->intersectionPopcount(domSimMask, cand.node, cand.lit.inverted());
                pool.push_back({cand, pop});
            }
            constexpr std::size_t kPairPoolCap = 40;
            if (pool.size() > kPairPoolCap) {
                std::nth_element(pool.begin(), pool.begin() + static_cast<std::ptrdiff_t>(kPairPoolCap), pool.end(),
                                 [](const RankedLit& a, const RankedLit& b) {
                                     return a.pop != b.pop ? a.pop < b.pop : a.cand.lit.raw() < b.cand.lit.raw();
                                 });
                pool.resize(kPairPoolCap);
            }
            std::sort(pool.begin(), pool.end(), [](const RankedLit& a, const RankedLit& b) {
                return a.pop != b.pop ? a.pop < b.pop : a.cand.lit.raw() < b.cand.lit.raw();
            });
            struct PairCand {
                std::size_t a;
                std::size_t b;
                bool strashHit;
                std::uint32_t score;
            };
            const auto packPair = [](aig::Literal x, aig::Literal y) noexcept -> std::uint64_t {
                std::uint32_t rx = x.raw();
                std::uint32_t ry = y.raw();
                if (rx > ry) std::swap(rx, ry);
                return (static_cast<std::uint64_t>(rx) << 32u) | static_cast<std::uint64_t>(ry);
            };
            std::vector<PairCand> pairs;
            pairs.reserve(64);
            for (std::size_t a = 0; a < pool.size(); ++a) {
                const auto& ca = pool[a].cand;
                for (std::size_t b = a + 1; b < pool.size(); ++b) {
                    const auto& cb = pool[b].cand;
                    if (ca.lit.variable() == cb.lit.variable()) {
                        continue;
                    }
                    if (!options_.sim->intersectsPair(domSimMask, ca.node, ca.lit.inverted(), cb.node, cb.lit.inverted())) {
                        const bool hit =
                            options_.strashMap != nullptr && options_.strashMap->count(packPair(ca.lit, cb.lit)) != 0;
                        pairs.push_back({a, b, hit, pool[a].pop + pool[b].pop});
                    }
                }
            }
            const auto pairLess = [](const PairCand& x, const PairCand& y) {
                if (x.strashHit != y.strashHit) return x.strashHit;
                return x.score < y.score;
            };
            if (pairs.size() > options_.maxPairProbes) {
                std::nth_element(pairs.begin(), pairs.begin() + static_cast<std::ptrdiff_t>(options_.maxPairProbes),
                                 pairs.end(), pairLess);
                pairs.resize(options_.maxPairProbes);
            }
            std::sort(pairs.begin(), pairs.end(), pairLess);
            for (const auto& pc : pairs) {
                if (baseDead || statistics_.limitReached || cancelled(options_, statistics_, "pair_probe")) {
                    break;
                }
                if (!consumeTrial(options_, statistics_, "pair_probe")) {
                    break;
                }
                ++statistics_.pairProbes;
                if (pc.strashHit) ++statistics_.pairStrashHits;
                const auto la = pool[pc.a].cand.lit;
                const auto lb = pool[pc.b].cand.lit;
                const auto mark = prop.contextLevel();
                prop.newContextLevel();
                bool conflicted = false;
                if (!prop.pushAssumption(la)) {
                    conflicted = true;
                } else {
                    const auto vb = prop.value(lb);
                    if (vb == false) {
                        auto sup = prop.decisionSupport(~lb).roots;
                        if (std::find(sup.begin(), sup.end(), la) != sup.end()) {
                            if (emit({la, lb}, {}, "Pair-Probe")) {
                                ++statistics_.pairCandidates;
                            }
                        } else {
                            emit({lb}, {}, "Pair-Probe");
                        }
                    } else if (!vb && !prop.pushAssumption(lb)) {
                        conflicted = true;
                    } else if (options_.collectCex && options_.sim != nullptr && statistics_.cexSamples.size() < 2) {
                        std::vector<std::pair<std::uint32_t, bool>> piVals;
                        for (const auto tl : prop.trail()) {
                            if (tl.isConstant()) continue;
                            const auto piIdx = options_.sim->piIndexOfVar(tl.variable());
                            if (piIdx != UINT32_MAX) {
                                piVals.emplace_back(piIdx, !tl.inverted());
                            }
                        }
                        if (!piVals.empty()) {
                            statistics_.cexSamples.push_back(std::move(piVals));
                        }
                    }
                }
                if (conflicted) {
                    const auto conflictRoots = prop.explainConflict().roots;
                    const bool hasA = std::find(conflictRoots.begin(), conflictRoots.end(), la) != conflictRoots.end();
                    const bool hasB = std::find(conflictRoots.begin(), conflictRoots.end(), lb) != conflictRoots.end();
                    if (!hasA && !hasB) {
                        baseDead = true;
                        ++statistics_.redundantDominators;
                        statistics_.redundancy.push_back({RedundancyEvent::Kind::Dominator, dom});
                    } else if (hasA && hasB) {
                        if (emit({la, lb}, {}, "Pair-Probe")) {
                            ++statistics_.pairCandidates;
                        }
                    } else {
                        emit({hasA ? la : lb}, {}, "Pair-Probe");
                    }
                }
                prop.cancelToContextLevel(mark);
            }
        }
        if (tiered && maxDepth > 1 && !rootsForDepthTwo.empty() && !baseDead && !statistics_.limitReached) {
            const auto bestSince = [&](std::size_t from, int initial) {
                for (std::size_t index = from; index < results.size(); ++index) {
                    initial = std::max(initial, tiered->gain(results[index]));
                }
                return initial;
            };
            // Re-open only chosen single assumptions. All fault projections, MAs, and valid
            // learned clauses stay in the same dominator context.
            const auto signaled = std::count_if(rootsForDepthTwo.begin(), rootsForDepthTwo.end(),
                                               [](const Root& root) { return root.signals != 0; });
            const GateSearchOpportunity opportunity{dom, rootsForDepthTwo.size(),
                                                     static_cast<std::size_t>(signaled), bestSince(firstAlternative, 0)};
            const auto promote = std::min(tiered->promote(opportunity), rootsForDepthTwo.size());
            if (promote != 0) {
                std::partial_sort(rootsForDepthTwo.begin(), rootsForDepthTwo.begin() + promote, rootsForDepthTwo.end(),
                                  [](const Root& a, const Root& b) {
                    if (a.signals != b.signals) return a.signals > b.signals;
                    if (a.visits != b.visits) return a.visits < b.visits;
                    return a.position < b.position;
                });
                gatheringRoots = false;
                depthLimit = maxDepth;
                const auto start = std::chrono::steady_clock::now();
                const auto beforeDeep = results.size();
                const auto beforeTrials = statistics_.trials;
                bool capped = false;
                for (std::size_t i = 0; i < promote && !baseDead && !statistics_.limitReached; ++i) {
                    if (cancelled(options_, statistics_, "deep_trial")) break;
                    const auto position = rootsForDepthTwo[i].position;
                    stopAtTrial = statistics_.trials +
                                  std::min(tiered->trialsPerRoot, options_.maxTrials - statistics_.trials);
                    sliceCutoff = false;
                    ++statistics_.promotedRoots;
                    explore(explore, position, position + 1);
                    capped |= sliceCutoff;
                }
                const auto deepSeconds = since(start);
                statistics_.profileDeep += deepSeconds;
                statistics_.deepTrials += statistics_.trials - beforeTrials;
                for (std::size_t index = beforeDeep; index < results.size(); ++index) {
                    statistics_.deepAlternativeIndices.push_back(index);
                }
                tiered->observe(opportunity, bestSince(beforeDeep, opportunity.shallowGain) - opportunity.shallowGain,
                                deepSeconds, capped || statistics_.limitReached);
            }
        }
        statistics_.profileTrials += since(trialsStart);
        }
    }
    statistics_.profileProjection = context_.profile().projectionSeconds;
    statistics_.profileSetup = context_.profile().propagationSeconds;
    recordSessionVisits();
    context_.clearFault();
    return results;
}

}  // namespace satrar::rar
