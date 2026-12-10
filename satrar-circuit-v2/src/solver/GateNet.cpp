#include "satrar/solver/GateNet.hpp"

#include <algorithm>
#include <stdexcept>

namespace satrar::solver {

GateNet::GateNet(const aig::Circuit& circuit) : GateNet(circuit, circuit.topologicalOrder()) {}

GateNet::GateNet(const aig::Circuit& circuit, const std::vector<aig::NodeId>& order) {
    aigOf_.reserve(order.size() + 1);
    isPi_.reserve(order.size() + 1);
    aigOf_.push_back(0);
    isPi_.push_back(0);
    std::uint32_t maxVar = 0;
    for (const auto id : order) {
        const auto& node = circuit.nodes()[id];
        if (!node.isPrimaryInput() && !node.isLogic()) {
            continue;
        }
        maxVar = std::max(maxVar, node.aagVar);
    }
    constexpr std::uint32_t kDenseTableLimit = 1u << 21;
    if (maxVar <= kDenseTableLimit) {
        denseByAig_.assign(static_cast<std::size_t>(maxVar) + 1, 0u);
    }
    for (const auto id : order) {
        const auto& node = circuit.nodes()[id];
        if (!node.isPrimaryInput() && !node.isLogic()) {
            continue;
        }
        const auto dense = static_cast<std::uint32_t>(aigOf_.size());
        if (node.aagVar < denseByAig_.size()) {
            denseByAig_[node.aagVar] = dense;
        } else {
            denseOf_.emplace(node.aagVar, dense);
        }
        if (node.isPrimaryInput()) {
            pis_.push_back(dense);
        }
        aigOf_.push_back(node.aagVar);
        isPi_.push_back(node.isPrimaryInput() ? 1 : 0);
    }
    incident_.assign(aigOf_.size(), {});
    gates_.reserve(order.size());
    for (const auto id : order) {
        const auto& node = circuit.nodes()[id];
        if (!node.isLogic()) {
            continue;
        }
        Gate gate;
        gate.kind = node.gateKind();
        gate.node = id;
        gate.aigVar = node.aagVar;
        gate.out = denseOfAig(node.aagVar);
        const auto index = static_cast<std::uint32_t>(gates_.size());
        auto add = [&](std::uint32_t var) {
            auto& list = incident_[var];
            if (list.empty() || list.back() != index) {
                list.push_back(index);
            }
            ++indexTouches_;
        };
        add(gate.out);
        if (node.isAnd()) {
            const auto& in = node.andInputs();
            gate.arity = 2;
            gate.left = pack(in.left);
            gate.right = pack(in.right);
            gate.aliased = (gate.left.var != 0 && (gate.left.var == gate.out || gate.left.var == gate.right.var)) ||
                           (gate.right.var != 0 && gate.right.var == gate.out);
            if (gate.left.var != gate.out) {
                add(gate.left.var);
            }
            if (gate.right.var != gate.out && gate.right.var != gate.left.var) {
                add(gate.right.var);
            }
        } else {
            const auto rawInputs = node.inputLiterals();
            gate.arity = static_cast<std::uint8_t>(std::min<std::size_t>(rawInputs.size(), 255));
            gate.inputs.reserve(rawInputs.size());
            for (const auto edge : rawInputs) {
                gate.inputs.push_back(pack(edge));
            }
            if (!gate.inputs.empty()) {
                gate.left = gate.inputs[0];
            }
            if (gate.inputs.size() > 1) {
                gate.right = gate.inputs[1];
            }
            for (std::size_t i = 0; i < gate.inputs.size() && !gate.aliased; ++i) {
                const auto varI = gate.inputs[i].var;
                if (varI == 0) continue;
                if (varI == gate.out) {
                    gate.aliased = true;
                    break;
                }
                for (std::size_t j = i + 1; j < gate.inputs.size(); ++j) {
                    if (varI == gate.inputs[j].var) {
                        gate.aliased = true;
                        break;
                    }
                }
            }
            for (const auto& edge : gate.inputs) {
                if (edge.var != gate.out) {
                    add(edge.var);
                }
            }
        }
        gates_.push_back(std::move(gate));
    }
}

std::uint32_t GateNet::denseOfAig(std::uint32_t aigVar) const {
    if (aigVar < denseByAig_.size()) {
        const auto dense = denseByAig_[aigVar];
        if (dense != 0u) {
            return dense;
        }
    } else {
        const auto it = denseOf_.find(aigVar);
        if (it != denseOf_.end()) {
            return it->second;
        }
    }
    throw std::out_of_range("AIG variable is not a signal in this net");
}

aig::Literal GateNet::literalOf(std::uint32_t dense, bool negated) const {
    if (dense == 0) {
        return aig::Literal(negated ? 1u : 0u);
    }
    const auto positive = aig::Literal::fromVariable(aigOf_.at(dense));
    return negated ? ~positive : positive;
}

GateNet::Edge GateNet::pack(aig::Literal lit) const {
    if (lit.isConstant()) {
        return Edge{0, lit.valueIfConstant()};
    }
    return Edge{denseOfAig(lit.variable()), lit.inverted()};
}

}  // namespace satrar::solver
