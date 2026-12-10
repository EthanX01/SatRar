#include "satrar/aig/Circuit.hpp"

#include <algorithm>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace satrar::aig {

namespace {

void throwValidation(const std::string& msg) {
    throw std::runtime_error(msg);
}

}  // namespace

const std::vector<WireRef>& Circuit::faninWires(NodeId id) const {
    if (id >= faninByNode_.size()) {
        static const std::vector<WireRef> empty;
        return empty;
    }
    return faninByNode_[id];
}

const std::vector<WireRef>& Circuit::fanoutWires(NodeId id) const {
    if (id >= fanoutByNode_.size()) {
        static const std::vector<WireRef> empty;
        return empty;
    }
    return fanoutByNode_[id];
}

bool Circuit::hasAigVar(std::uint32_t aigVar) const noexcept {
    if (aigVar < denseVarToNode_.size()) {
        return denseVarToNode_[aigVar] != kInvalidNodeId;
    }
    if (aigVar < kDenseVarLimit) {
        return false;
    }
    return aigVarToNode_.find(aigVar) != aigVarToNode_.end();
}

void Circuit::registerAigVar(std::uint32_t aigVar, NodeId id) {
    if (aigVar < kDenseVarLimit) {
        if (aigVar >= denseVarToNode_.size()) {
            denseVarToNode_.resize(static_cast<std::size_t>(aigVar) + 1, kInvalidNodeId);
        }
        denseVarToNode_[aigVar] = id;
        return;
    }
    aigVarToNode_[aigVar] = id;
}

void Circuit::reserveNodes(std::size_t count) {
    nodes_.reserve(count);
    faninByNode_.reserve(count);
    fanoutByNode_.reserve(count);
}

NodeId Circuit::findNodeByAigVar(std::uint32_t aigVar) const {
    if (aigVar < denseVarToNode_.size()) {
        return denseVarToNode_[aigVar];
    }
    if (aigVar < kDenseVarLimit) {
        return kInvalidNodeId;
    }
    const auto it = aigVarToNode_.find(aigVar);
    if (it == aigVarToNode_.end()) {
        return kInvalidNodeId;
    }
    return it->second;
}

NodeId Circuit::resolveDriverNode(Literal lit) const {
    if (lit.isConstant()) {
        return lit.valueIfConstant() ? constTrueId_ : constFalseId_;
    }
    return findNodeByAigVar(lit.variable());
}

Literal Circuit::driverLiteral(WireRef wire) const {
    if (!wire.valid() || wire.destination >= nodes_.size()) {
        throw std::out_of_range("invalid wire");
    }
    const Node& dst = nodes_[wire.destination];
    if (!dst.isLogic()) {
        throw std::logic_error("driver literal requested for a non-gate pin");
    }
    const auto inputs = dst.inputLiterals();
    if (wire.inputPin >= inputs.size()) {
        throw std::out_of_range("gate pin is out of range");
    }
    return inputs[wire.inputPin];
}

NodeId Circuit::addConstantNode(bool value) {
  const NodeId id = static_cast<NodeId>(nodes_.size());
    Node n;
    n.kind = NodeKind::Constant;
    n.aagVar = 0;
    nodes_.push_back(std::move(n));
    if (fanoutByNode_.size() < nodes_.size()) {
        fanoutByNode_.resize(nodes_.size());
    }
    if (value) {
        constTrueId_ = id;
    } else {
        constFalseId_ = id;
    }
    return id;
}

NodeId Circuit::addPrimaryInput(std::uint32_t aigVar, std::optional<std::string> symbol) {
    if (aigVar == 0) {
        throwValidation("primary input AIG variable must be >= 1");
    }
    if (hasAigVar(aigVar)) {
        throwValidation("duplicate primary input variable");
    }
    const NodeId id = static_cast<NodeId>(nodes_.size());
    Node n;
    n.kind = NodeKind::PrimaryInput;
    n.aagVar = aigVar;
    n.symbol = std::move(symbol);
    nodes_.push_back(std::move(n));
    registerAigVar(aigVar, id);
    primaryInputIds_.push_back(id);
    if (fanoutByNode_.size() < nodes_.size()) {
        fanoutByNode_.resize(nodes_.size());
    }
    return id;
}

NodeId Circuit::addAndGate(std::uint32_t aigVar, Literal left, Literal right) {
    if (aigVar == 0) {
        throwValidation("AND gate variable must be >= 1");
    }
    if (hasAigVar(aigVar)) {
        throwValidation("duplicate AND variable");
    }
    const NodeId id = static_cast<NodeId>(nodes_.size());
    Node n;
    n.kind = NodeKind::And;
    n.aagVar = aigVar;
    n.data = AndInputs{left, right};
    nodes_.push_back(std::move(n));
    registerAigVar(aigVar, id);
    if (faninByNode_.size() < nodes_.size()) {
        faninByNode_.resize(nodes_.size());
        fanoutByNode_.resize(nodes_.size());
    }
    const WireRef w0{id, 0};
    const WireRef w1{id, 1};
    faninByNode_[id] = {w0, w1};
    const NodeId leftDrv = resolveDriverNode(left);
    const NodeId rightDrv = resolveDriverNode(right);
    if (leftDrv != kInvalidNodeId) {
        fanoutByNode_[leftDrv].push_back(w0);
    }
    if (rightDrv != kInvalidNodeId) {
        fanoutByNode_[rightDrv].push_back(w1);
    }
    return id;
}

NodeId Circuit::addLogicGate(std::uint32_t aigVar, GateKind kind, std::vector<Literal> inputs) {
    const bool unary = kind == GateKind::Not || kind == GateKind::Buf;
    const bool parity = kind == GateKind::Xor || kind == GateKind::Xnor;
    if (inputs.empty() || inputs.size() > 255 || (unary && inputs.size() != 1) || (parity && inputs.size() < 2)) {
        throwValidation("gate arity does not match its kind");
    }
    if (kind == GateKind::And && inputs.size() == 2) {
        return addAndGate(aigVar, inputs[0], inputs[1]);
    }
    if (aigVar == 0) {
        throwValidation("gate variable must be >= 1");
    }
    if (hasAigVar(aigVar)) {
        throwValidation("duplicate gate variable");
    }
    const NodeId id = static_cast<NodeId>(nodes_.size());
    Node node;
    node.kind = NodeKind::Logic;
    node.aagVar = aigVar;
    node.data = GateInputs{kind, std::move(inputs)};
    nodes_.push_back(std::move(node));
    registerAigVar(aigVar, id);
    if (faninByNode_.size() < nodes_.size()) {
        faninByNode_.resize(nodes_.size());
        fanoutByNode_.resize(nodes_.size());
    }
    const auto stored = nodes_[id].inputLiterals();
    faninByNode_[id].reserve(stored.size());
    for (std::uint8_t pin = 0; pin < stored.size(); ++pin) {
        const WireRef wire{id, pin};
        faninByNode_[id].push_back(wire);
        const NodeId driver = resolveDriverNode(stored[pin]);
        if (driver != kInvalidNodeId) {
            fanoutByNode_[driver].push_back(wire);
        }
    }
    return id;
}

NodeId Circuit::addLogicGateDeferred(std::uint32_t aigVar, GateKind kind, std::vector<Literal> inputs) {
    const bool unary = kind == GateKind::Not || kind == GateKind::Buf;
    const bool parity = kind == GateKind::Xor || kind == GateKind::Xnor;
    if (inputs.empty() || inputs.size() > 255 || (unary && inputs.size() != 1) || (parity && inputs.size() < 2)) {
        throwValidation("gate arity does not match its kind");
    }
    if (aigVar == 0) {
        throwValidation("gate variable must be >= 1");
    }
    if (hasAigVar(aigVar)) {
        throwValidation("duplicate gate variable");
    }
    const NodeId id = static_cast<NodeId>(nodes_.size());
    Node node;
    if (kind == GateKind::And && inputs.size() == 2) {
        node.kind = NodeKind::And;
        node.aagVar = aigVar;
        node.data = AndInputs{inputs[0], inputs[1]};
    } else {
        node.kind = NodeKind::Logic;
        node.aagVar = aigVar;
        node.data = GateInputs{kind, std::move(inputs)};
    }
    nodes_.push_back(std::move(node));
    registerAigVar(aigVar, id);
    return id;
}

void Circuit::addPrimaryOutput(Literal lit, std::optional<std::string> symbol) {
    primaryOutputs_.push_back(lit);
    outputSymbols_.push_back(std::move(symbol));
}

void Circuit::setInputSymbol(std::size_t index, std::string symbol) {
    nodes_.at(primaryInputIds_.at(index)).symbol = std::move(symbol);
}

void Circuit::setOutputSymbol(std::size_t index, std::string symbol) {
    outputSymbols_.at(index) = std::move(symbol);
}

void Circuit::setComment(std::string c) {
    comment_ = std::move(c);
}

void Circuit::setNodeSymbol(NodeId id, std::string symbol) {
    nodes_.at(id).symbol = std::move(symbol);
}

void Circuit::setBenchBoundary(BenchBoundary boundary) {
    flipFlops_ = boundary.flipFlops.size();
    boundary_ = std::move(boundary);
}

void Circuit::setAigerBoundary(AigerBoundary boundary) {
    if (boundary.active) {
        flipFlops_ = boundary.latches.size();
    }
    aigerBoundary_ = std::move(boundary);
}

void Circuit::copyInterfaceFrom(const Circuit& source) {
    boundary_ = source.boundary_;
    aigerBoundary_ = source.aigerBoundary_;
    flipFlops_ = source.flipFlops_;
    for (Node& node : nodes_) {
        if (node.aagVar == 0 || node.symbol) continue;
        const auto id = source.findNodeByAigVar(node.aagVar);
        if (id == kInvalidNodeId || !source.nodes()[id].symbol) continue;
        node.symbol = source.nodes()[id].symbol;
    }
}

namespace {

Literal substituteVar(Literal use, std::uint32_t oldVar, Literal replacement) {
    if (use.isConstant()) {
        return use;
    }
    if (use.variable() != oldVar) {
        return use;
    }
    return use.inverted() ? ~replacement : replacement;
}

}  // namespace

void Circuit::substituteAigVar(std::uint32_t oldAigVar, Literal replacement, NodeId except) {
    for (NodeId id = 0; id < nodes_.size(); ++id) {
        Node& node = nodes_[id];
        if (id == except || !node.isLogic()) {
            continue;
        }
        if (node.isAnd()) {
            auto inputs = node.andInputs();
            inputs.left = substituteVar(inputs.left, oldAigVar, replacement);
            inputs.right = substituteVar(inputs.right, oldAigVar, replacement);
            node.data = inputs;
        } else {
            auto inputs = std::get<GateInputs>(node.data);
            for (Literal& edge : inputs.inputs) {
                edge = substituteVar(edge, oldAigVar, replacement);
            }
            node.data = std::move(inputs);
        }
    }
    for (Literal& po : primaryOutputs_) {
        po = substituteVar(po, oldAigVar, replacement);
    }
    rebuildFaninFanout();
}

void Circuit::replaceFanin(NodeId gateId, std::uint8_t pin, Literal lit) {
    if (gateId >= nodes_.size() || !nodes_[gateId].isLogic()) {
        throwValidation("replaceFanin: not a gate");
    }
    if (nodes_[gateId].isAnd()) {
        if (pin > 1) {
            throwValidation("replaceFanin: AND pin must be 0 or 1");
        }
        AndInputs in = nodes_[gateId].andInputs();
        if (pin == 0) {
            in.left = lit;
        } else {
            in.right = lit;
        }
        nodes_[gateId].data = in;
    } else {
        auto inputs = std::get<GateInputs>(nodes_[gateId].data);
        if (pin >= inputs.inputs.size()) {
            throwValidation("replaceFanin: pin is out of range");
        }
        inputs.inputs[pin] = lit;
        nodes_[gateId].data = std::move(inputs);
    }
    rebuildFaninFanout();
}

void Circuit::replaceAndFanin(NodeId andId, std::uint8_t pin, Literal lit) { replaceFanin(andId, pin, lit); }

void Circuit::rebuildFaninFanout() {
    faninByNode_.assign(nodes_.size(), {});
    fanoutByNode_.assign(nodes_.size(), {});

    for (NodeId dst = 0; dst < nodes_.size(); ++dst) {
        const Node& node = nodes_[dst];
        if (!node.isLogic()) {
            continue;
        }
        const auto inputs = node.inputLiterals();
        faninByNode_[dst].reserve(inputs.size());
        for (std::uint8_t pin = 0; pin < inputs.size(); ++pin) {
            const WireRef wire{dst, pin};
            faninByNode_[dst].push_back(wire);
            const NodeId driver = resolveDriverNode(inputs[pin]);
            if (driver != kInvalidNodeId) {
                fanoutByNode_[driver].push_back(wire);
            }
        }
    }
}

void Circuit::validate() const {
    (void)validateAndTopo();
}

std::vector<NodeId> Circuit::validateAndTopo() const {
    if (constFalseId_ == kInvalidNodeId || constTrueId_ == kInvalidNodeId) {
        throwValidation("circuit missing constant nodes");
    }
    for (const NodeId pi : primaryInputIds_) {
        if (pi >= nodes_.size() || !nodes_[pi].isPrimaryInput()) {
            throwValidation("invalid primary input index");
        }
    }
    for (const Node& node : nodes_) {
        if (!node.isLogic()) {
            continue;
        }
        for (const Literal edge : node.inputLiterals()) {
            if (edge.isConstant()) {
                continue;
            }
            if (findNodeByAigVar(edge.variable()) == kInvalidNodeId) {
                std::ostringstream os;
                os << "undefined fanin variable " << edge.variable();
                throwValidation(os.str());
            }
        }
    }

    for (const auto output : primaryOutputs_) {
        if (resolveDriverNode(output) == kInvalidNodeId) {
            throwValidation("undefined primary output variable");
        }
    }
    auto order = topologicalOrder();
    if (order.size() != nodes_.size()) {
        throwValidation("combinational cycle detected");
    }
    return order;
}

std::vector<NodeId> Circuit::topologicalOrder() const {
    std::vector<std::size_t> indeg(nodes_.size(), 0);
    std::vector<std::vector<NodeId>> adj(nodes_.size());
    for (NodeId dst = 0; dst < nodes_.size(); ++dst) {
        if (!nodes_[dst].isLogic()) {
            continue;
        }
        for (const WireRef& w : faninByNode_[dst]) {
            const Literal lit = driverLiteral(w);
            const NodeId src = resolveDriverNode(lit);
            if (src == kInvalidNodeId) {
                continue;
            }
            adj[src].push_back(dst);
            ++indeg[dst];
        }
    }

    std::queue<NodeId> q;
    for (NodeId i = 0; i < nodes_.size(); ++i) {
        if (indeg[i] == 0) {
            q.push(i);
        }
    }

    std::vector<NodeId> order;
    order.reserve(nodes_.size());
    while (!q.empty()) {
        const NodeId u = q.front();
        q.pop();
        order.push_back(u);
        for (const NodeId v : adj[u]) {
            if (--indeg[v] == 0) {
                q.push(v);
            }
        }
    }
    if (order.size() != nodes_.size()) {
        return {};
    }
    return order;
}

namespace {

bool literalValue(Literal lit, const std::unordered_map<std::uint32_t, bool>& signal) {
    if (lit.isConstant()) {
        return lit.valueIfConstant();
    }
    const auto it = signal.find(lit.variable());
    if (it == signal.end()) {
        throw std::runtime_error("missing value for AIG variable");
    }
    const bool v = it->second;
    return lit.inverted() ? !v : v;
}

}  // namespace

std::vector<bool> Circuit::evaluate(const std::vector<bool>& primaryInputValues) const {
    if (primaryInputValues.size() != primaryInputIds_.size()) {
        throwValidation("primary input assignment size mismatch");
    }

    std::unordered_map<std::uint32_t, bool> signal;
    for (std::size_t i = 0; i < primaryInputIds_.size(); ++i) {
        signal[nodes_[primaryInputIds_[i]].aagVar] = primaryInputValues[i];
    }

    const auto order = topologicalOrder();
    if (order.empty()) {
        throwValidation("cannot evaluate: cyclic or invalid circuit");
    }

    for (const NodeId id : order) {
        const Node& n = nodes_[id];
        if (!n.isLogic()) {
            continue;
        }
        std::vector<bool> bits;
        bits.reserve(n.inputLiterals().size());
        for (const Literal edge : n.inputLiterals()) {
            bits.push_back(literalValue(edge, signal));
        }
        signal[n.aagVar] = evaluateGate(n.gateKind(), bits);
    }

    std::vector<bool> outputs;
    outputs.reserve(primaryOutputs_.size());
    for (const Literal po : primaryOutputs_) {
        outputs.push_back(literalValue(po, signal));
    }
    return outputs;
}

CircuitStats Circuit::stats() const {
    CircuitStats s;
    s.primaryInputs = primaryInputIds_.size();
    s.primaryOutputs = primaryOutputs_.size();
    s.maxAigVar = 0;
    for (const Node& n : nodes_) {
        if (n.isAnd()) {
            ++s.andGates;
        } else if (n.isLogic()) {
            ++s.logicGates;
        }
        if (n.isLogic()) {
            ++s.gatesByKind[static_cast<std::size_t>(n.gateKind())];
        }
        s.maxAigVar = std::max(s.maxAigVar, n.aagVar);
    }
    s.flipFlops = flipFlops_;
    s.wires = 0;
    for (const Node& n : nodes_) {
        if (n.isLogic()) {
            s.wires += n.inputLiterals().size();
        }
    }
    return s;
}

Circuit Circuit::clone() const {
    Circuit c;
    c.nodes_ = nodes_;
    c.primaryInputIds_ = primaryInputIds_;
    c.primaryOutputs_ = primaryOutputs_;
    c.outputSymbols_ = outputSymbols_;
    c.aigVarToNode_ = aigVarToNode_;
    c.denseVarToNode_ = denseVarToNode_;
    c.faninByNode_ = faninByNode_;
    c.fanoutByNode_ = fanoutByNode_;
    c.constFalseId_ = constFalseId_;
    c.constTrueId_ = constTrueId_;
    c.comment_ = comment_;
    c.flipFlops_ = flipFlops_;
    c.boundary_ = boundary_;
    c.aigerBoundary_ = aigerBoundary_;
    return c;
}

Circuit Circuit::strashToAig() const {
    bool onlyAnd = true;
    for (const Node& node : nodes_) {
        if (node.isLogic() && !node.isAnd()) {
            onlyAnd = false;
            break;
        }
    }
    if (onlyAnd) {
        return clone();
    }
    Circuit result;
    result.addConstantNode(false);
    result.addConstantNode(true);
    std::unordered_map<std::uint32_t, Literal> mapped;
    std::uint32_t next = 0;
    for (const NodeId id : primaryInputIds_) {
        const auto& pi = nodes_[id];
        result.addPrimaryInput(pi.aagVar, pi.symbol);
        mapped.emplace(pi.aagVar, Literal::fromVariable(pi.aagVar));
        next = std::max(next, pi.aagVar);
    }
    const auto mapLit = [&](Literal edge) {
        if (edge.isConstant()) {
            return edge;
        }
        const auto found = mapped.find(edge.variable());
        if (found == mapped.end()) {
            throw std::logic_error("strash uses a gate before it is defined");
        }
        return edge.inverted() ? ~found->second : found->second;
    };
    const auto addAnd = [&](Literal left, Literal right) {
        if (left == Literal(0) || right == Literal(0) || left == ~right) {
            return Literal(0);
        }
        if (left == Literal(1) || left == right) {
            return right;
        }
        if (right == Literal(1)) {
            return left;
        }
        result.addAndGate(++next, left, right);
        return Literal::fromVariable(next);
    };
    const auto addAndN = [&](const std::vector<Literal>& inputs) {
        Literal acc = Literal(1);
        for (const Literal edge : inputs) {
            acc = addAnd(acc, edge);
        }
        return acc;
    };
    const auto addXor = [&](Literal left, Literal right) {
        const Literal p = addAnd(left, ~right);
        const Literal q = addAnd(~left, right);
        return ~addAnd(~p, ~q);
    };
    for (const NodeId id : topologicalOrder()) {
        const Node& node = nodes_[id];
        if (!node.isLogic()) {
            continue;
        }
        std::vector<Literal> inputs;
        for (const Literal edge : node.inputLiterals()) {
            inputs.push_back(mapLit(edge));
        }
        Literal value(0);
        switch (node.gateKind()) {
            case GateKind::And: value = addAndN(inputs); break;
            case GateKind::Nand: value = ~addAndN(inputs); break;
            case GateKind::Or: {
                std::vector<Literal> inverted;
                for (const Literal edge : inputs) {
                    inverted.push_back(~edge);
                }
                value = ~addAndN(inverted);
                break;
            }
            case GateKind::Nor: {
                std::vector<Literal> inverted;
                for (const Literal edge : inputs) {
                    inverted.push_back(~edge);
                }
                value = addAndN(inverted);
                break;
            }
            case GateKind::Xor: {
                value = inputs.at(0);
                for (std::size_t i = 1; i < inputs.size(); ++i) {
                    value = addXor(value, inputs[i]);
                }
                break;
            }
            case GateKind::Xnor: {
                value = inputs.at(0);
                for (std::size_t i = 1; i < inputs.size(); ++i) {
                    value = addXor(value, inputs[i]);
                }
                value = ~value;
                break;
            }
            case GateKind::Not: value = ~inputs.at(0); break;
            case GateKind::Buf: value = inputs.at(0); break;
        }
        mapped.emplace(node.aagVar, value);
    }
    for (std::size_t i = 0; i < primaryOutputs_.size(); ++i) {
        result.addPrimaryOutput(mapLit(primaryOutputs_[i]), outputSymbols_[i]);
    }
    if (comment_) {
        result.setComment(*comment_);
    }
    if (aigerBoundary_.active) {
        result.setAigerBoundary(aigerBoundary_);
    } else if (!boundary_.inputs.empty() || !boundary_.outputs.empty() || !boundary_.flipFlops.empty()) {
        result.setBenchBoundary(boundary_);
    } else {
        result.setFlipFlopCount(flipFlops_);
    }
    result.validate();
    return result;
}

}  // namespace satrar::aig
