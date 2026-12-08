#include "satrar/rar/NativeRewrite.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace satrar::rar {
namespace {

using aig::GateKind;
using aig::Literal;
using aig::NodeId;

bool matchesPort(Literal edge, const std::string& driver, const std::string& port) {
    if (edge.isConstant()) return port == (edge.valueIfConstant() ? "CONST1" : "CONST0");
    return !edge.inverted() && driver == port;
}

}  // namespace

NativeRewriteIndex::NativeRewriteIndex(const aig::Circuit& circuit)
    : circuit_(circuit), refs_(circuit.nodes().size()), outputs_(refs_.size()),
      ports_(circuit.primaryOutputs().size()), names_(refs_.size()), live_(refs_.size()) {
    const auto registerRef = [&](Literal edge) {
        if (edge.isConstant()) return;
        auto& refs = refs_.at(circuit.findNodeByAigVar(edge.variable()));
        ++refs.total;
        refs.inverted += edge.inverted();
    };
    for (NodeId id = 0; id < circuit.nodes().size(); ++id) {
        const auto& node = circuit.nodes()[id];
        if (node.isConstant()) continue;
        maxVar_ = std::max(maxVar_, node.aagVar);
        names_[id] = node.symbol.value_or("g" + std::to_string(node.aagVar));
        if (names_[id].rfind("satrar_gate_", 0) == 0) usedNames_.insert(names_[id]);
        if (!node.isLogic()) continue;
        ++gates_;
        for (const auto edge : node.inputLiterals()) registerRef(edge);
    }
    std::vector<NodeId> pending;
    for (std::size_t i = 0; i < circuit.primaryOutputs().size(); ++i) {
        const auto edge = circuit.primaryOutputs()[i];
        registerRef(edge);
        if (!edge.isConstant()) {
            const auto id = circuit.findNodeByAigVar(edge.variable());
            outputs_[id].push_back(i);
            pending.push_back(id);
        }
    }
    std::unordered_set<std::string> seenPorts;
    const auto port = [&](const std::string& name, std::size_t pos) {
        if (!seenPorts.insert(name).second) return;
        if (name.rfind("satrar_gate_", 0) == 0) usedNames_.insert(name);
        ports_.at(pos).push_back(name);
        const auto edge = circuit.primaryOutputs().at(pos);
        const auto driver = edge.isConstant() ? std::string{} : names_.at(circuit.findNodeByAigVar(edge.variable()));
        gates_ += !matchesPort(edge, driver, name);
    };
    for (const auto& terminal : circuit.benchBoundary().outputs) port(terminal.name, terminal.poIndex);
    for (const auto& flop : circuit.benchBoundary().flipFlops) port(flop.d, flop.dPoIndex);
    for (const auto& refs : refs_) gates_ += refs.inverted > 0;
    while (!pending.empty()) {
        const auto id = pending.back();
        pending.pop_back();
        if (live_[id]) continue;
        live_[id] = true;
        for (const auto wire : circuit.faninWires(id)) {
            const auto edge = circuit.driverLiteral(wire);
            if (!edge.isConstant()) pending.push_back(circuit.findNodeByAigVar(edge.variable()));
        }
    }
}

NativeRewrite::NativeRewrite(const NativeRewriteIndex& index) : index_(index), gates_(index.gates_) {}

NodeId NativeRewrite::driver(Literal edge) const {
    const auto var = edge.variable();
    if (var <= index_.maxVar_) {
        const auto id = index_.circuit_.findNodeByAigVar(var);
        if (id != aig::kInvalidNodeId) return id;
    } else if (var - index_.maxVar_ <= addedNames_.size()) {
        return static_cast<NodeId>(index_.names_.size() + var - index_.maxVar_ - 1);
    }
    throw std::invalid_argument("unknown native rewrite literal");
}

std::uint32_t NativeRewrite::variable(NodeId id) const {
    if (id < index_.names_.size()) return index_.circuit_.nodes()[id].aagVar;
    return index_.maxVar_ + static_cast<std::uint32_t>(id - index_.names_.size() + 1);
}

const std::string& NativeRewrite::name(NodeId id) const {
    if (id < index_.names_.size()) return index_.names_[id];
    return addedNames_.at(id - index_.names_.size());
}

NativeRewrite::Gate NativeRewrite::gate(NodeId id) const {
    const auto found = changed_.find(id);
    if (found != changed_.end()) return found->second;
    const auto& node = index_.circuit_.nodes().at(id);
    return {node.gateKind(), node.inputLiterals()};
}

Literal NativeRewrite::output(std::size_t port) const {
    const auto found = outputs_.find(port);
    if (found != outputs_.end()) return found->second;
    return index_.circuit_.primaryOutputs().at(port);
}

bool NativeRewrite::aliases(Literal edge, const std::string& port) const {
    return !matchesPort(edge, edge.isConstant() ? std::string{} : name(driver(edge)), port);
}

void NativeRewrite::enqueue(NodeId id) {
    if (id < index_.names_.size() && !index_.circuit_.nodes()[id].isLogic()) return;
    if (removed_.count(id) == 0 && queued_.insert(id).second) pending_.push_back(id);
}

void NativeRewrite::adjust(Literal edge, int delta) {
    if (edge.isConstant()) return;
    const auto id = driver(edge);
    const auto initial = id < index_.refs_.size() ? index_.refs_[id] : NativeRewriteIndex::References{};
    auto& refs = refs_.try_emplace(id, initial).first->second;
    const bool wasInverted = refs.inverted > 0;
    refs.total += delta;
    if (edge.inverted()) refs.inverted += delta;
    gates_ += int(refs.inverted > 0) - int(wasInverted);
    if (refs.total == 0) enqueue(id);
}

void NativeRewrite::update(NodeId id, Gate value) {
    const auto before = gate(id);
    for (const auto edge : before.inputs) adjust(edge, -1);
    for (std::size_t pin = 0; pin < value.inputs.size(); ++pin) {
        const auto edge = value.inputs[pin];
        adjust(edge, 1);
        if (!edge.isConstant()) users_[driver(edge)].push_back({id, static_cast<std::uint8_t>(pin)});
    }
    changed_.insert_or_assign(id, std::move(value));
    enqueue(id);
}

void NativeRewrite::replaceUses(NodeId source, Literal replacement, NodeId excluded) {
    const auto old = Literal::fromVariable(variable(source));
    if (old == replacement) return;
    std::vector<aig::WireRef> wires;
    std::vector<std::size_t> ports;
    if (source < index_.names_.size()) {
        wires = index_.circuit_.fanoutWires(source);
        ports = index_.outputs_[source];
    }
    const auto added = users_.find(source);
    if (added != users_.end()) wires.insert(wires.end(), added->second.begin(), added->second.end());
    const auto addedPorts = outputUsers_.find(source);
    if (addedPorts != outputUsers_.end()) ports.insert(ports.end(), addedPorts->second.begin(), addedPorts->second.end());
    for (const auto wire : wires) {
        if (wire.destination == excluded || removed_.count(wire.destination) != 0) continue;
        auto value = gate(wire.destination);
        if (wire.inputPin >= value.inputs.size()) continue;
        auto& edge = value.inputs[wire.inputPin];
        if (edge != old && edge != ~old) continue;
        edge = edge.inverted() ? ~replacement : replacement;
        update(wire.destination, std::move(value));
    }
    for (const auto port : ports) {
        const auto before = output(port);
        if (before != old && before != ~old) continue;
        const auto after = before.inverted() ? ~replacement : replacement;
        for (const auto& name : index_.ports_[port]) {
            gates_ += int(aliases(after, name)) - int(aliases(before, name));
        }
        adjust(before, -1);
        adjust(after, 1);
        outputs_[port] = after;
        if (!after.isConstant()) outputUsers_[driver(after)].push_back(port);
    }
}

Literal NativeRewrite::append(GateKind kind, std::vector<Literal> inputs) {
    if (index_.maxVar_ + addedNames_.size() >= 0x7fffffffu) {
        throw std::overflow_error("out of native gate variables");
    }
    const auto id = static_cast<NodeId>(index_.names_.size() + addedNames_.size());
    auto symbol = "satrar_gate_" + std::to_string(variable(id));
    while (index_.usedNames_.count(symbol) != 0) symbol += '_';
    addedNames_.push_back(std::move(symbol));
    refs_.emplace(id, NativeRewriteIndex::References{});
    changed_.emplace(id, Gate{kind, {}});
    ++gates_;
    update(id, {kind, std::move(inputs)});
    return Literal::fromVariable(variable(id));
}

void NativeRewrite::add(const Alternative& alternative, bool absorbIntoDominator) {
    std::visit([&](const auto& candidate) {
        const auto dom = candidate.attachment.dominator;
        const bool isSa1 = candidate.attachment.dominatorStuckAt == analysis::StuckAt::One;
        if (!index_.circuit_.nodes().at(dom).isLogic()) throw std::invalid_argument("invalid attachment gate");
        if constexpr (std::is_same_v<std::decay_t<decltype(candidate)>, WireAlternative>) {
            // Direct removal marker: AND(dom, 1) == dom (sa0) and OR(dom, ~1) == OR(dom, 0) == dom (sa1).
            if (candidate.source == Literal(1)) return;
        }
        const auto domGate = gate(dom);
        constexpr std::size_t kMaxAbsorbedArity = 8;
        const auto canAbsorbDom = [&](GateKind kind) {
            if (!absorbIntoDominator) return false;
            if (kind == GateKind::Not || kind == GateKind::Buf) return true;
            if (domGate.inputs.size() >= kMaxAbsorbedArity) return false;
            if (!isSa1) return kind == GateKind::And || kind == GateKind::Nor;
            return kind == GateKind::Or || kind == GateKind::Nand;
        };
        const bool absorb = canAbsorbDom(domGate.kind);
        // Under sa0: dom_new = AND(dom, condition) where condition = source (wire) or NAND(operands) (gate).
        // Under sa1: dom_new = OR(dom, ~condition) = NAND(a, b, condition) when dom is NAND(a, b).
        const bool needNegCondition =
            (isSa1 && !(absorb && (domGate.kind == GateKind::Nand || domGate.kind == GateKind::Not))) ||
            (!isSa1 && absorb && (domGate.kind == GateKind::Nor || domGate.kind == GateKind::Not));
        Literal condition;
        if constexpr (std::is_same_v<std::decay_t<decltype(candidate)>, WireAlternative>) {
            condition = candidate.source;
        } else {
            auto operands = candidate.conjunction;
            if (operands.empty()) throw std::invalid_argument("empty gate alternative");
            if (candidate.disjunction.size() == 1) {
                operands.push_back(candidate.disjunction.front());
            } else if (!candidate.disjunction.empty()) {
                operands.push_back(append(GateKind::Or, candidate.disjunction));
            }
            if (operands.size() == 1) {
                condition = ~operands.front();
            } else if (needNegCondition) {
                // Directly emit AND(operands) == ~condition to avoid NAND + NOT inversion.
                const auto trigger = append(GateKind::And, std::move(operands));
                if (!isSa1 && absorb && domGate.kind == GateKind::Nor) {
                    auto next = domGate;
                    next.inputs.push_back(trigger);
                    update(dom, std::move(next));
                } else if (!isSa1 && absorb && domGate.kind == GateKind::Not) {
                    auto next = domGate;
                    next.kind = GateKind::Nor;
                    next.inputs.push_back(trigger);
                    update(dom, std::move(next));
                } else if (isSa1 && absorb && domGate.kind == GateKind::Or) {
                    auto next = domGate;
                    next.inputs.push_back(trigger);
                    update(dom, std::move(next));
                } else if (isSa1 && absorb && domGate.kind == GateKind::Buf) {
                    auto next = domGate;
                    next.kind = GateKind::Or;
                    next.inputs.push_back(trigger);
                    update(dom, std::move(next));
                } else {
                    const auto wrapper = append(GateKind::Or, {Literal::fromVariable(variable(dom)), trigger});
                    replaceUses(dom, wrapper, driver(wrapper));
                }
                return;
            } else {
                condition = append(GateKind::Nand, std::move(operands));
            }
        }
        if (absorb) {
            auto next = domGate;
            if (!isSa1) {
                if (next.kind == GateKind::And) {
                    next.inputs.push_back(condition);
                    update(dom, std::move(next));
                    return;
                }
                if (next.kind == GateKind::Nor) {
                    next.inputs.push_back(~condition);
                    update(dom, std::move(next));
                    return;
                }
                if (next.kind == GateKind::Not) {
                    next.kind = GateKind::Nor;
                    next.inputs.push_back(~condition);
                    update(dom, std::move(next));
                    return;
                }
                if (next.kind == GateKind::Buf) {
                    next.kind = GateKind::And;
                    next.inputs.push_back(condition);
                    update(dom, std::move(next));
                    return;
                }
            } else {
                if (next.kind == GateKind::Nand) {
                    next.inputs.push_back(condition);
                    update(dom, std::move(next));
                    return;
                }
                if (next.kind == GateKind::Or) {
                    next.inputs.push_back(~condition);
                    update(dom, std::move(next));
                    return;
                }
                if (next.kind == GateKind::Not) {
                    next.kind = GateKind::Nand;
                    next.inputs.push_back(condition);
                    update(dom, std::move(next));
                    return;
                }
                if (next.kind == GateKind::Buf) {
                    next.kind = GateKind::Or;
                    next.inputs.push_back(~condition);
                    update(dom, std::move(next));
                    return;
                }
            }
        }
        if (!isSa1) {
            const auto wrapper = append(GateKind::And, {Literal::fromVariable(variable(dom)), condition});
            replaceUses(dom, wrapper, driver(wrapper));
        } else {
            const auto wrapper = append(GateKind::Or, {Literal::fromVariable(variable(dom)), ~condition});
            replaceUses(dom, wrapper, driver(wrapper));
        }
    }, alternative);
}

void NativeRewrite::drop(NodeId id) {
    removed_.insert(id);
    --gates_;
    for (const auto edge : gate(id).inputs) adjust(edge, -1);
}

void NativeRewrite::fold(NodeId id) {
    const auto changed = changed_.find(id);
    if (changed == changed_.end()) return;
    auto value = changed->second;
    std::vector<Literal> inputs;
    inputs.reserve(value.inputs.size());
    std::optional<Literal> replacement;
    const bool negative = value.kind == GateKind::Not || value.kind == GateKind::Nand ||
                          value.kind == GateKind::Nor || value.kind == GateKind::Xnor;
    if (value.kind == GateKind::Not || value.kind == GateKind::Buf) {
        const auto edge = value.inputs.front();
        if (edge.isConstant()) replacement = negative ? ~edge : edge;
    } else {
        const bool isAnd = value.kind == GateKind::And || value.kind == GateKind::Nand;
        const bool parity = value.kind == GateKind::Xor || value.kind == GateKind::Xnor;
        bool invert = negative;
        for (const auto edge : value.inputs) {
            if (!edge.isConstant()) {
                inputs.push_back(edge);
            } else if (parity) {
                invert ^= edge.valueIfConstant();
            } else if (edge.valueIfConstant() != isAnd) {
                replacement = Literal(static_cast<std::uint32_t>(edge.valueIfConstant() != negative));
                break;
            }
        }
        if (!replacement && inputs.size() >= 2) {
            if (!parity) {
                std::vector<Literal> unique;
                unique.reserve(inputs.size());
                for (const auto edge : inputs) {
                    bool seenSame = false;
                    bool seenComp = false;
                    for (const auto prev : unique) {
                        if (prev == edge) {
                            seenSame = true;
                            break;
                        }
                        if (prev == ~edge) {
                            seenComp = true;
                            break;
                        }
                    }
                    if (seenComp) {
                        const auto base = Literal(static_cast<unsigned>(!isAnd));
                        replacement = negative ? ~base : base;
                        break;
                    }
                    if (!seenSame) unique.push_back(edge);
                }
                if (!replacement) inputs = std::move(unique);
            } else {
                std::vector<Literal> reduced;
                reduced.reserve(inputs.size());
                for (const auto edge : inputs) {
                    bool cancelled = false;
                    for (std::size_t idx = 0; idx < reduced.size(); ++idx) {
                        if (reduced[idx] == edge) {
                            reduced.erase(reduced.begin() + static_cast<std::ptrdiff_t>(idx));
                            cancelled = true;
                            break;
                        }
                        if (reduced[idx] == ~edge) {
                            reduced.erase(reduced.begin() + static_cast<std::ptrdiff_t>(idx));
                            invert ^= true;
                            cancelled = true;
                            break;
                        }
                    }
                    if (!cancelled) reduced.push_back(edge);
                }
                inputs = std::move(reduced);
            }
        }
        if (!replacement) {
            if (inputs.empty()) {
                replacement = Literal(static_cast<std::uint32_t>(isAnd != invert));
            } else if (inputs.size() == 1) {
                replacement = invert ? ~inputs.front() : inputs.front();
            } else if (inputs.size() != value.inputs.size() || (parity && invert != negative)) {
                if (parity) value.kind = invert ? GateKind::Xnor : GateKind::Xor;
                value.inputs = std::move(inputs);
                update(id, std::move(value));
            }
        }
    }
    if (replacement) {
        replaceUses(id, *replacement);
        drop(id);
    }
}

void NativeRewrite::remove(analysis::PinFault target) {
    auto value = gate(target.wire.destination);
    value.inputs.at(target.wire.inputPin) = Literal(static_cast<std::uint32_t>(target.stuckAt));
    update(target.wire.destination, std::move(value));
    while (!pending_.empty()) {
        const auto id = pending_.back();
        pending_.pop_back();
        queued_.erase(id);
        if (removed_.count(id) != 0) continue;
        const auto found = refs_.find(id);
        const auto count = found == refs_.end() ? index_.refs_[id].total : found->second.total;
        if (count == 0) {
            drop(id);
        } else {
            fold(id);
        }
    }
}

aig::Circuit NativeRewrite::materialize() const {
    const auto& original = index_.circuit_;
    aig::Circuit built;
    built.reserveNodes(index_.names_.size() + addedNames_.size());
    built.addConstantNode(false);
    built.addConstantNode(true);
    for (const auto id : original.primaryInputIds()) {
        const auto& node = original.nodes()[id];
        built.addPrimaryInput(node.aagVar, node.symbol);
    }
    for (NodeId id = 0; id < index_.names_.size() + addedNames_.size(); ++id) {
        if (id < index_.names_.size() && !original.nodes()[id].isLogic()) continue;
        if (removed_.count(id) != 0) continue;
        auto data = gate(id);
        const auto dst = built.addLogicGateDeferred(variable(id), data.kind, std::move(data.inputs));
        built.setNodeSymbol(dst, name(id));
    }
    for (std::size_t index = 0; index < original.primaryOutputs().size(); ++index) {
        built.addPrimaryOutput(output(index), original.outputSymbols()[index]);
    }
    built.setBenchBoundary(original.benchBoundary());
    if (const auto comment = original.comment()) built.setComment(*comment);
    built.rebuildFaninFanout();
    built.validate();
    return built;
}

std::vector<std::uint32_t> NativeRewrite::affectedVariables() const {
    std::vector<std::uint32_t> vars;
    vars.reserve(refs_.size() + changed_.size());
    for (const auto& item : refs_) vars.push_back(variable(item.first));
    for (const auto& item : changed_) vars.push_back(variable(item.first));
    std::sort(vars.begin(), vars.end());
    vars.erase(std::unique(vars.begin(), vars.end()), vars.end());
    return vars;
}

std::size_t NativeRewrite::newlySingleUseGates() const {
    return static_cast<std::size_t>(std::count_if(refs_.begin(), refs_.end(), [&](const auto& entry) {
        const auto& [id, refs] = entry;
        return id < index_.refs_.size() && refs.total == 1 && index_.refs_[id].total > 1 &&
               index_.circuit_.nodes()[id].isLogic() && removed_.count(id) == 0;
    }));
}

int NativeRewrite::maxUnlockedMffc(int cap) const {
    if (cap <= 0) return 0;
    const auto baseCount = index_.refs_.size();
    const auto isLogicNode = [&](NodeId id) {
        return id >= baseCount || index_.circuit_.nodes()[id].isLogic();
    };
    const auto baseRefs = [&](NodeId id) -> NativeRewriteIndex::References {
        const auto it = refs_.find(id);
        if (it != refs_.end()) return it->second;
        return id < baseCount ? index_.refs_[id] : NativeRewriteIndex::References{};
    };
    std::vector<NodeId> roots;
    for (const auto& [id, refs] : refs_) {
        if (removed_.count(id) != 0 || !isLogicNode(id) || refs.total != 1) continue;
        if (id >= baseCount || index_.refs_[id].total > 1) {
            roots.push_back(id);
        }
    }
    if (roots.empty()) return 0;
    int best = 0;
    std::unordered_map<NodeId, NativeRewriteIndex::References> sim;
    std::unordered_set<NodeId> dropped;
    std::vector<NodeId> todo;
    for (const auto root : roots) {
        sim.clear();
        dropped.clear();
        todo.clear();
        int gained = 0;
        const auto rootRef = baseRefs(root);
        if (rootRef.inverted > 0) ++gained;
        dropped.insert(root);
        todo.push_back(root);
        while (!todo.empty() && gained < cap) {
            const auto cur = todo.back();
            todo.pop_back();
            ++gained;
            if (gained >= cap) break;
            const auto g = gate(cur);
            for (const auto edge : g.inputs) {
                if (edge.isConstant()) continue;
                const auto drv = driver(edge);
                if (removed_.count(drv) != 0 || dropped.count(drv) != 0) continue;
                auto& r = sim.try_emplace(drv, baseRefs(drv)).first->second;
                const bool wasInv = r.inverted > 0;
                --r.total;
                if (edge.inverted()) --r.inverted;
                if (wasInv && r.inverted == 0) ++gained;
                if (r.total == 0 && isLogicNode(drv) && dropped.insert(drv).second) {
                    todo.push_back(drv);
                }
            }
        }
        best = std::max(best, std::min(gained, cap));
        if (best >= cap) break;
    }
    return best;
}

std::vector<std::uint32_t> NativeRewrite::triggerVariables() const {
    const auto baseCount = index_.refs_.size();
    std::vector<std::uint32_t> vars;
    std::unordered_set<std::uint32_t> seen;
    const auto pushVar = [&](NodeId id) {
        if (removed_.count(id) != 0) return;
        if (id < baseCount && !index_.circuit_.nodes()[id].isLogic()) return;
        const auto var = variable(id);
        if (seen.insert(var).second) vars.push_back(var);
    };
    const auto pushFanoutReceivers = [&](NodeId id) {
        if (id < baseCount) {
            for (const auto wire : index_.circuit_.fanoutWires(id)) pushVar(wire.destination);
        }
        const auto added = users_.find(id);
        if (added != users_.end()) {
            for (const auto wire : added->second) pushVar(wire.destination);
        }
    };
    // Priority 1: surviving fanout receivers of newly-single-use gates (exact MFFC collapse triggers).
    std::vector<NodeId> singleUse;
    for (const auto& [id, refs] : refs_) {
        if (id < baseCount && refs.total == 1 && index_.refs_[id].total > 1 &&
            index_.circuit_.nodes()[id].isLogic() && removed_.count(id) == 0) {
            singleUse.push_back(id);
        }
    }
    std::sort(singleUse.begin(), singleUse.end());
    for (const auto id : singleUse) pushFanoutReceivers(id);

    // Priority 2: newly added wrapper/logic gates and their direct receivers.
    for (std::size_t i = 0; i < addedNames_.size(); ++i) {
        const auto id = static_cast<NodeId>(baseCount + i);
        pushVar(id);
        pushFanoutReceivers(id);
    }

    // Priority 3: surviving changed gates (e.g. attachment/receiver gates) and their receivers.
    std::vector<NodeId> modified;
    modified.reserve(changed_.size());
    for (const auto& [id, _] : changed_) {
        if (id < baseCount && removed_.count(id) == 0) modified.push_back(id);
    }
    std::sort(modified.begin(), modified.end());
    for (const auto id : modified) {
        pushVar(id);
        pushFanoutReceivers(id);
    }
    return vars;
}

std::vector<std::string> NativeRewrite::removedGates() const {
    std::vector<std::string> names;
    for (const auto id : removed_) {
        if (id < index_.names_.size()) names.push_back(name(id));
    }
    std::sort(names.begin(), names.end());
    return names;
}

}  // namespace satrar::rar
