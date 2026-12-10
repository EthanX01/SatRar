#include "satrar/rar/AigRewrite.hpp"

#include <algorithm>
#include <deque>
#include <stdexcept>

namespace satrar::rar {
namespace {

std::pair<aig::Literal, aig::Literal> canonicalPair(aig::Literal a, aig::Literal b) noexcept {
    if (a.raw() <= b.raw()) {
        return {a, b};
    }
    return {b, a};
}

}  // namespace

AigRewriteIndex::AigRewriteIndex(const aig::Circuit& circuit)
    : AigRewriteIndex(circuit, circuit.topologicalOrder()) {}

AigRewriteIndex::AigRewriteIndex(const aig::Circuit& circuit, const std::vector<aig::NodeId>& topo)
    : circuit_(circuit),
      refs_(circuit.nodes().size(), 0),
      fanouts_(circuit.nodes().size()),
      outputUsers_(circuit.nodes().size()),
      live_(circuit.nodes().size(), false),
      level_(circuit.nodes().size(), 0) {
    const auto& nodes = circuit.nodes();
    for (aig::NodeId id = 0; id < nodes.size(); ++id) {
        const auto& node = nodes[id];
        maxVar_ = std::max(maxVar_, node.aagVar);
        if (node.isLogic() && !node.isAnd()) {
            throw std::invalid_argument("AigRewriteIndex requires a pure 2-input AND circuit");
        }
    }

    // Mark live cone from all primary outputs (including latch D next-state pseudo-POs).
    std::vector<aig::NodeId> stack;
    for (std::size_t port = 0; port < circuit.primaryOutputs().size(); ++port) {
        const auto lit = circuit.primaryOutputs()[port];
        if (lit.isConstant()) {
            continue;
        }
        const auto id = circuit.findNodeByAigVar(lit.variable());
        if (id == aig::kInvalidNodeId) {
            continue;
        }
        ++refs_[id];
        outputUsers_[id].push_back(port);
        if (!live_[id]) {
            live_[id] = true;
            stack.push_back(id);
        }
    }
    while (!stack.empty()) {
        const auto id = stack.back();
        stack.pop_back();
        if (!nodes[id].isAnd()) {
            continue;
        }
        const auto& in = nodes[id].andInputs();
        for (const auto edge : {in.left, in.right}) {
            if (edge.isConstant()) {
                continue;
            }
            const auto src = circuit.findNodeByAigVar(edge.variable());
            if (src != aig::kInvalidNodeId && !live_[src]) {
                live_[src] = true;
                stack.push_back(src);
            }
        }
    }

    strash_.reserve(nodes.size() * 2u);
    for (const auto id : topo) {
        const auto& node = nodes[id];
        if (!node.isAnd() || !live_[id]) {
            continue;
        }
        ++andCount_;
        const auto& in = node.andInputs();
        int lv0 = 0;
        int lv1 = 0;
        if (!in.left.isConstant()) {
            const auto src = circuit.findNodeByAigVar(in.left.variable());
            ++refs_[src];
            fanouts_[src].push_back(id);
            lv0 = level_[src];
        }
        if (!in.right.isConstant()) {
            const auto src = circuit.findNodeByAigVar(in.right.variable());
            ++refs_[src];
            if (in.left.isConstant() || src != circuit.findNodeByAigVar(in.left.variable())) {
                fanouts_[src].push_back(id);
            }
            lv1 = level_[src];
        }
        level_[id] = 1 + std::max(lv0, lv1);
        maxLevel_ = std::max(maxLevel_, level_[id]);
        const auto key = packKey(in.left, in.right);
        strash_.emplace(key, id);
    }
}

std::string AigRewriteIndex::name(aig::NodeId id) const {
    const auto& node = circuit_.nodes().at(id);
    if (node.symbol && !node.symbol->empty()) {
        return *node.symbol;
    }
    if (node.isPrimaryInput()) {
        return "i" + std::to_string(node.aagVar);
    }
    if (node.isAnd()) {
        return "a" + std::to_string(node.aagVar);
    }
    return id == circuit_.constTrueId() ? "1" : "0";
}

AigRewrite::AigRewrite(const AigRewriteIndex& index)
    : index_(index),
      nextNodeId_(static_cast<aig::NodeId>(index.circuit_.nodes().size())),
      nextVar_(index.maxVar_),
      andCount_(index.andCount_) {}

aig::NodeId AigRewrite::driver(aig::Literal literal) const {
    if (literal.isConstant()) {
        return aig::kInvalidNodeId;
    }
    const auto var = literal.variable();
    if (const auto it = addedVarToNode_.find(var); it != addedVarToNode_.end()) {
        return it->second;
    }
    return index_.circuit_.findNodeByAigVar(var);
}

std::uint32_t AigRewrite::variable(aig::NodeId id) const {
    if (id < index_.circuit_.nodes().size()) {
        return index_.circuit_.nodes()[id].aagVar;
    }
    return addedVars_.at(id);
}

bool AigRewrite::isAndNode(aig::NodeId id) const {
    if (id == aig::kInvalidNodeId) {
        return false;
    }
    if (id < index_.circuit_.nodes().size()) {
        return index_.circuit_.nodes()[id].isAnd();
    }
    return changed_.count(id) != 0;
}

bool AigRewrite::isAlive(aig::NodeId id) const {
    if (id == aig::kInvalidNodeId || removed_.count(id) != 0) {
        return false;
    }
    if (id < index_.circuit_.nodes().size()) {
        return index_.live_[id];
    }
    return changed_.count(id) != 0;
}

AigRewrite::Pair AigRewrite::inputsOf(aig::NodeId id) const {
    if (const auto it = changed_.find(id); it != changed_.end()) {
        return it->second;
    }
    const auto& in = index_.circuit_.nodes()[id].andInputs();
    return {in.left, in.right};
}

int AigRewrite::refCount(aig::NodeId id) const {
    if (const auto it = refs_.find(id); it != refs_.end()) {
        return it->second;
    }
    return id < index_.refs_.size() ? index_.refs_[id] : 0;
}

aig::Literal AigRewrite::output(std::size_t port) const {
    if (const auto it = outputs_.find(port); it != outputs_.end()) {
        return it->second;
    }
    return index_.circuit_.primaryOutputs()[port];
}

const std::vector<aig::NodeId>& AigRewrite::fanoutsOf(aig::NodeId id) const {
    if (const auto it = fanouts_.find(id); it != fanouts_.end()) {
        return it->second;
    }
    if (id < index_.fanouts_.size()) {
        return index_.fanouts_[id];
    }
    static const std::vector<aig::NodeId> kEmpty;
    return kEmpty;
}

std::vector<aig::NodeId>& AigRewrite::mutableFanouts(aig::NodeId id) {
    auto [it, inserted] = fanouts_.try_emplace(id);
    if (inserted && id < index_.fanouts_.size()) {
        it->second = index_.fanouts_[id];
    }
    return it->second;
}

std::vector<std::size_t>& AigRewrite::mutableOutputUsers(aig::NodeId id) {
    auto [it, inserted] = outputUsers_.try_emplace(id);
    if (inserted && id < index_.outputUsers_.size()) {
        it->second = index_.outputUsers_[id];
    }
    return it->second;
}

aig::NodeId AigRewrite::lookupStrash(aig::Literal a, aig::Literal b) const {
    const auto key = AigRewriteIndex::packKey(a, b);
    if (const auto it = strashOverride_.find(key); it != strashOverride_.end()) {
        const auto id = it->second;
        return (id != aig::kInvalidNodeId && isAlive(id)) ? id : aig::kInvalidNodeId;
    }
    if (const auto it = index_.strash_.find(key); it != index_.strash_.end()) {
        const auto id = it->second;
        if (isAlive(id) && changed_.count(id) == 0) {
            return id;
        }
    }
    return aig::kInvalidNodeId;
}

void AigRewrite::unregisterStrash(aig::NodeId id, Pair pair) {
    const auto key = AigRewriteIndex::packKey(pair.first, pair.second);
    if (lookupStrash(pair.first, pair.second) == id) {
        strashOverride_[key] = aig::kInvalidNodeId;
    }
}

void AigRewrite::registerStrash(aig::NodeId id, Pair pair) {
    const auto key = AigRewriteIndex::packKey(pair.first, pair.second);
    strashOverride_[key] = id;
}

bool AigRewrite::wouldCreateCycle(aig::NodeId source, aig::NodeId target, aig::NodeId excludedConsumer) const {
    if (target == aig::kInvalidNodeId || !isAndNode(target)) {
        return false;
    }
    if (target == source) {
        return true;
    }
    std::deque<aig::NodeId> queue;
    std::unordered_set<aig::NodeId> visited;
    for (const auto consumer : fanoutsOf(source)) {
        if (consumer == excludedConsumer || !isAlive(consumer)) {
            continue;
        }
        if (consumer == target) {
            return true;
        }
        if (visited.insert(consumer).second) {
            queue.push_back(consumer);
        }
    }
    while (!queue.empty()) {
        const auto current = queue.front();
        queue.pop_front();
        for (const auto next : fanoutsOf(current)) {
            if (!isAlive(next)) {
                continue;
            }
            if (next == target) {
                return true;
            }
            if (visited.insert(next).second) {
                queue.push_back(next);
            }
        }
    }
    return false;
}

void AigRewrite::addFanout(aig::NodeId src, aig::NodeId dst) {
    if (src == aig::kInvalidNodeId) {
        return;
    }
    auto& list = mutableFanouts(src);
    if (std::find(list.begin(), list.end(), dst) == list.end()) {
        list.push_back(dst);
    }
}

void AigRewrite::removeFanout(aig::NodeId src, aig::NodeId dst) {
    if (src == aig::kInvalidNodeId) {
        return;
    }
    auto& list = mutableFanouts(src);
    const auto it = std::find(list.begin(), list.end(), dst);
    if (it != list.end()) {
        *it = list.back();
        list.pop_back();
    }
}

void AigRewrite::adjustRef(aig::Literal lit, int delta) {
    const auto src = driver(lit);
    if (src == aig::kInvalidNodeId) {
        return;
    }
    auto& count = refs_.try_emplace(src, refCount(src)).first->second;
    count += delta;
    if (count == 0 && isAndNode(src) && isAlive(src)) {
        drop(src);
    }
}

void AigRewrite::enqueue(aig::NodeId id) {
    if (isAndNode(id) && isAlive(id) && queued_.insert(id).second) {
        pending_.push_back(id);
    }
}

void AigRewrite::drop(aig::NodeId id) {
    if (!isAndNode(id) || !isAlive(id)) {
        return;
    }
    const auto oldInputs = inputsOf(id);
    unregisterStrash(id, oldInputs);
    removed_.insert(id);
    --andCount_;
    const auto d0 = driver(oldInputs.first);
    const auto d1 = driver(oldInputs.second);
    removeFanout(d0, id);
    if (d1 != d0) {
        removeFanout(d1, id);
    }
    adjustRef(oldInputs.first, -1);
    adjustRef(oldInputs.second, -1);
}

void AigRewrite::updateInputs(aig::NodeId id, aig::Literal a, aig::Literal b) {
    const auto oldInputs = inputsOf(id);
    const Pair newInputs{a, b};
    if (oldInputs == newInputs) {
        return;
    }
    unregisterStrash(id, oldInputs);
    const auto oldD0 = driver(oldInputs.first);
    const auto oldD1 = driver(oldInputs.second);
    const auto newD0 = driver(newInputs.first);
    const auto newD1 = driver(newInputs.second);

    // Add new refs/fanouts before releasing old ones so shared fanins do not prematurely drop.
    changed_[id] = newInputs;
    addFanout(newD0, id);
    if (newD1 != newD0) {
        addFanout(newD1, id);
    }
    adjustRef(newInputs.first, +1);
    adjustRef(newInputs.second, +1);

    if (oldD0 != newD0 && oldD0 != newD1) {
        removeFanout(oldD0, id);
    }
    if (oldD1 != oldD0 && oldD1 != newD0 && oldD1 != newD1) {
        removeFanout(oldD1, id);
    }
    adjustRef(oldInputs.first, -1);
    adjustRef(oldInputs.second, -1);
    enqueue(id);
}

void AigRewrite::replaceUses(aig::NodeId source, aig::Literal replacement, aig::NodeId excludedConsumer) {
    if (!valid_) {
        return;
    }
    const auto sourceVar = variable(source);
    if (!replacement.isConstant() && replacement.variable() == sourceVar && !replacement.inverted()) {
        return;
    }
    const auto repDriver = driver(replacement);
    if (wouldCreateCycle(source, repDriver, excludedConsumer)) {
        valid_ = false;
        cycleRejected_ = true;
        return;
    }

    const auto substitute = [&](aig::Literal edge) -> aig::Literal {
        if (edge.isConstant() || edge.variable() != sourceVar) {
            return edge;
        }
        return edge.inverted() ? ~replacement : replacement;
    };

    const auto consumers = fanoutsOf(source);
    for (const auto consumer : consumers) {
        if (consumer == excludedConsumer || !isAlive(consumer)) {
            continue;
        }
        const auto cur = inputsOf(consumer);
        const auto next0 = substitute(cur.first);
        const auto next1 = substitute(cur.second);
        if (next0 != cur.first || next1 != cur.second) {
            updateInputs(consumer, next0, next1);
        }
    }

    auto& outPorts = mutableOutputUsers(source);
    if (!outPorts.empty()) {
        const auto portsCopy = outPorts;
        outPorts.clear();
        for (const auto port : portsCopy) {
            const auto cur = output(port);
            const auto next = substitute(cur);
            if (next != cur) {
                outputs_[port] = next;
                adjustRef(next, +1);
                if (repDriver != aig::kInvalidNodeId) {
                    mutableOutputUsers(repDriver).push_back(port);
                }
                adjustRef(cur, -1);
            } else {
                outPorts.push_back(port);
            }
        }
    }

    if (refCount(source) == 0 && isAndNode(source) && isAlive(source)) {
        drop(source);
    }
}

aig::Literal AigRewrite::appendAnd(aig::Literal a, aig::Literal b, bool* hitStrash, aig::NodeId forbiddenStrash) {
    if (hitStrash) {
        *hitStrash = false;
    }
    if (a == aig::Literal(0) || b == aig::Literal(0) || a == ~b) {
        return aig::Literal(0);
    }
    if (a == aig::Literal(1) || a == b) {
        return b;
    }
    if (b == aig::Literal(1)) {
        return a;
    }
    const auto pair = canonicalPair(a, b);
    if (const auto existing = lookupStrash(pair.first, pair.second);
        existing != aig::kInvalidNodeId && existing != forbiddenStrash) {
        if (hitStrash) {
            *hitStrash = true;
        }
        ++strashHits_;
        return aig::Literal::fromVariable(variable(existing));
    }

    const auto id = nextNodeId_++;
    const auto var = ++nextVar_;
    addedVars_.emplace(id, var);
    addedVarToNode_.emplace(var, id);
    changed_.emplace(id, pair);
    refs_.emplace(id, 0);
    ++andCount_;
    ++addedCount_;

    const auto d0 = driver(pair.first);
    const auto d1 = driver(pair.second);
    addFanout(d0, id);
    if (d1 != d0) {
        addFanout(d1, id);
    }
    adjustRef(pair.first, +1);
    adjustRef(pair.second, +1);
    registerStrash(id, pair);
    return aig::Literal::fromVariable(var);
}

void AigRewrite::fold(aig::NodeId id) {
    if (!valid_ || !isAndNode(id) || !isAlive(id)) {
        return;
    }
    const auto [a, b] = inputsOf(id);
    if (a == aig::Literal(0) || b == aig::Literal(0) || a == ~b) {
        replaceUses(id, aig::Literal(0));
        return;
    }
    if (a == aig::Literal(1) || a == b) {
        replaceUses(id, b);
        return;
    }
    if (b == aig::Literal(1)) {
        replaceUses(id, a);
        return;
    }
    if (const auto existing = lookupStrash(a, b); existing != aig::kInvalidNodeId && existing != id) {
        if (!wouldCreateCycle(id, existing, aig::kInvalidNodeId)) {
            ++strashHits_;
            replaceUses(id, aig::Literal::fromVariable(variable(existing)));
            return;
        }
    }
    registerStrash(id, canonicalPair(a, b));
}

void AigRewrite::drainPending() {
    while (valid_ && !pending_.empty()) {
        const auto id = pending_.back();
        pending_.pop_back();
        queued_.erase(id);
        fold(id);
    }
}

void AigRewrite::add(const Alternative& alternative) {
    if (!valid_) {
        return;
    }
    if (const auto* wire = std::get_if<WireAlternative>(&alternative)) {
        const auto dom = wire->attachment.dominator;
        const bool isSa1 = wire->attachment.dominatorStuckAt == analysis::StuckAt::One;
        if (wire->source == aig::Literal(1)) {
            // Direct redundancy (no-op wrapper for both sa0 and sa1).
            return;
        }
        const auto domLit = aig::Literal::fromVariable(variable(dom));
        if (!isSa1) {
            // sa0: D' = AND(D, S)
            // First check direct strash(D, S).
            if (const auto directHit = lookupStrash(domLit, wire->source); directHit != aig::kInvalidNodeId) {
                if (!wouldCreateCycle(dom, directHit, directHit)) {
                    ++strashHits_;
                    replaceUses(dom, aig::Literal::fromVariable(variable(directHit)), directHit);
                    drainPending();
                    return;
                }
            }
            // O(1) associative strash probe on single-fanout D = AND(x, y) (only when dom != target gate,
            // so remove(target) still operates on the live target gate):
            // (x & y) & S == strash(x, S) & y == strash(y, S) & x (net 0 new ANDs if D dies!).
            if (dom != wire->attachment.target.wire.destination && isAndNode(dom) && isAlive(dom) &&
                refCount(dom) == 1) {
                const auto [x, y] = inputsOf(dom);
                const auto tryAssoc = [&](aig::Literal grouped, aig::Literal other) -> bool {
                    const auto hit = lookupStrash(grouped, wire->source);
                    if (hit == aig::kInvalidNodeId || hit == dom) {
                        return false;
                    }
                    if (wouldCreateCycle(dom, hit, aig::kInvalidNodeId)) {
                        return false;
                    }
                    const auto hitLit = aig::Literal::fromVariable(variable(hit));
                    const auto w = appendAnd(hitLit, other);
                    const auto wDriver = driver(w);
                    if (wouldCreateCycle(dom, wDriver, wDriver)) {
                        // Safe rollback isn't needed because candidate is discarded on cycle.
                        valid_ = false;
                        cycleRejected_ = true;
                        return true;
                    }
                    ++assocStrashHits_;
                    replaceUses(dom, w, wDriver);
                    drainPending();
                    return true;
                };
                if (tryAssoc(x, y) || tryAssoc(y, x)) {
                    return;
                }
            }
            const auto wrapper = appendAnd(domLit, wire->source);
            replaceUses(dom, wrapper, driver(wrapper));
            drainPending();
            return;
        }
        // sa1: D' = D | ~S = ~AND(~D, S) (pure 2-input AND with complemented edge, zero NOT/OR nodes).
        const auto invWrapper = appendAnd(~domLit, wire->source);
        replaceUses(dom, ~invWrapper, driver(invWrapper));
        drainPending();
        return;
    }

    // Fallback for GateAlternative if enabled (conjunction/disjunction lowered to 2-input AND).
    // Never strash-alias the target gate itself, because remove(target) is about to overwrite it.
    const auto& gate = std::get<GateAlternative>(alternative);
    const auto dom = gate.attachment.dominator;
    const auto targetGate = gate.attachment.target.wire.destination;
    const bool isSa1 = gate.attachment.dominatorStuckAt == analysis::StuckAt::One;
    aig::Literal conj = aig::Literal(1);
    for (const auto lit : gate.conjunction) {
        conj = appendAnd(conj, lit, nullptr, targetGate);
    }
    aig::Literal inner = conj;
    if (!gate.disjunction.empty()) {
        aig::Literal notDisj = aig::Literal(1);
        for (const auto lit : gate.disjunction) {
            notDisj = appendAnd(notDisj, ~lit, nullptr, targetGate);
        }
        inner = appendAnd(conj, ~notDisj, nullptr, targetGate);
    }
    const aig::Literal cond = ~inner;
    const auto domLit = aig::Literal::fromVariable(variable(dom));
    if (!isSa1) {
        const auto wrapper = appendAnd(domLit, cond, nullptr, targetGate);
        replaceUses(dom, wrapper, driver(wrapper));
    } else {
        const auto invWrapper = appendAnd(~domLit, cond, nullptr, targetGate);
        replaceUses(dom, ~invWrapper, driver(invWrapper));
    }
    drainPending();
}

void AigRewrite::remove(analysis::PinFault target) {
    if (!valid_) {
        return;
    }
    const auto id = target.wire.destination;
    if (!isAndNode(id) || !isAlive(id)) {
        return;
    }
    auto [a, b] = inputsOf(id);
    const auto constant = aig::Literal(static_cast<std::uint32_t>(target.stuckAt));
    if (target.wire.inputPin == 0) {
        a = constant;
    } else if (target.wire.inputPin == 1) {
        b = constant;
    } else {
        throw std::out_of_range("AigRewrite::remove: AND pin out of range");
    }
    updateInputs(id, a, b);
    drainPending();
}

aig::Circuit AigRewrite::materialize() const {
    return materializeWithTopo().first;
}

std::pair<aig::Circuit, std::vector<aig::NodeId>> AigRewrite::materializeWithTopo() const {
    if (!valid_) {
        throw std::runtime_error("AigRewrite::materialize called on invalid/cyclic overlay");
    }
    const auto& src = index_.circuit_;
    const auto& nodes = src.nodes();
    aig::Circuit result;
    result.reserveNodes(2u + src.primaryInputIds().size() + static_cast<std::size_t>(std::max(0, andCount_)));
    result.addConstantNode(false);
    result.addConstantNode(true);
    for (const auto piId : src.primaryInputIds()) {
        const auto& pi = nodes[piId];
        result.addPrimaryInput(pi.aagVar, pi.symbol);
    }
    for (aig::NodeId id = 0; id < nodes.size(); ++id) {
        if (!nodes[id].isAnd() || !isAlive(id)) {
            continue;
        }
        const auto [a, b] = inputsOf(id);
        result.addLogicGateDeferred(nodes[id].aagVar, aig::GateKind::And, {a, b});
    }
    for (const auto& [id, var] : addedVars_) {
        if (!isAlive(id)) {
            continue;
        }
        const auto [a, b] = inputsOf(id);
        result.addLogicGateDeferred(var, aig::GateKind::And, {a, b});
    }
    for (std::size_t port = 0; port < src.primaryOutputs().size(); ++port) {
        result.addPrimaryOutput(output(port), src.outputSymbols()[port]);
    }
    if (src.comment()) {
        result.setComment(*src.comment());
    }
    result.rebuildFaninFanout();
    result.copyInterfaceFrom(src);
    auto topo = result.validateAndTopo();
    return {std::move(result), std::move(topo)};
}

std::vector<std::uint32_t> AigRewrite::affectedVariables() const {
    std::unordered_set<std::uint32_t> vars;
    for (const auto& [id, _] : changed_) {
        vars.insert(variable(id));
    }
    for (const auto id : removed_) {
        vars.insert(variable(id));
    }
    for (const auto& [id, _] : refs_) {
        vars.insert(variable(id));
    }
    std::vector<std::uint32_t> result(vars.begin(), vars.end());
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<std::uint32_t> AigRewrite::triggerVariables() const {
    std::unordered_set<std::uint32_t> vars;
    for (const auto& [id, _] : changed_) {
        if (isAlive(id)) {
            vars.insert(variable(id));
        }
    }
    for (const auto& [id, count] : refs_) {
        if (isAlive(id) && count == 1 && id < index_.refs_.size() && index_.refs_[id] > 1) {
            vars.insert(variable(id));
            for (const auto consumer : fanoutsOf(id)) {
                if (isAlive(consumer)) {
                    vars.insert(variable(consumer));
                }
            }
        }
    }
    std::vector<std::uint32_t> result(vars.begin(), vars.end());
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<std::string> AigRewrite::removedGates() const {
    std::vector<std::string> names;
    names.reserve(removed_.size());
    for (const auto id : removed_) {
        if (id < index_.circuit_.nodes().size()) {
            names.push_back(index_.name(id));
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::size_t AigRewrite::newlySingleUseGates() const {
    std::size_t count = 0;
    for (const auto& [id, refs] : refs_) {
        if (isAndNode(id) && isAlive(id) && refs == 1 && id < index_.refs_.size() && index_.refs_[id] > 1) {
            ++count;
        }
    }
    return count;
}

int AigRewrite::maxUnlockedMffc(int cap) const {
    int best = 0;
    for (const auto& [root, refs] : refs_) {
        if (!isAndNode(root) || !isAlive(root) || refs != 1) {
            continue;
        }
        if (root < index_.refs_.size() && index_.refs_[root] <= 1) {
            continue;
        }
        std::unordered_map<aig::NodeId, int> rem;
        std::vector<aig::NodeId> stack{root};
        int size = 0;
        while (!stack.empty() && size < cap) {
            const auto id = stack.back();
            stack.pop_back();
            if (!isAndNode(id) || !isAlive(id)) {
                continue;
            }
            ++size;
            const auto [a, b] = inputsOf(id);
            for (const auto edge : {a, b}) {
                const auto src = driver(edge);
                if (!isAndNode(src) || !isAlive(src)) {
                    continue;
                }
                auto& r = rem.try_emplace(src, refCount(src)).first->second;
                if (--r == 0) {
                    stack.push_back(src);
                }
            }
        }
        best = std::max(best, size);
    }
    return best;
}

}  // namespace satrar::rar
