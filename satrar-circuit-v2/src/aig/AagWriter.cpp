#include "satrar/aig/AagWriter.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace satrar::aig {

void AagWriter::write(const Circuit& circuit, std::ostream& out) {
    for (const Node& node : circuit.nodes()) {
        if (node.isLogic() && !node.isAnd()) {
            write(circuit.strashToAig(), out);
            return;
        }
    }
    circuit.validate();
    const CircuitStats st = circuit.stats();
    const auto& boundary = circuit.aigerBoundary();
    const bool hasAigerBoundary = boundary.active;
    const std::size_t numLatches = hasAigerBoundary ? boundary.latches.size() : 0u;
    const std::size_t numInputs = hasAigerBoundary ? boundary.numPrimaryInputs : st.primaryInputs;
    const std::size_t numOutputs = hasAigerBoundary ? boundary.numPrimaryOutputs : st.primaryOutputs;

    if (hasAigerBoundary) {
        if (numInputs + numLatches != circuit.primaryInputIds().size() ||
            numOutputs + numLatches != circuit.primaryOutputs().size()) {
            throw std::runtime_error("AagWriter: AigerBoundary does not match circuit PI/PO counts");
        }
    }

    const auto order = circuit.topologicalOrder();
    const bool preserveLegacyVars = (numLatches == 0u) && (st.maxAigVar == numInputs + st.andGates);
    if (preserveLegacyVars) {
        out << "aag " << st.maxAigVar << ' ' << numInputs << " 0 " << numOutputs << ' ' << st.andGates << '\n';
        for (const NodeId id : circuit.primaryInputIds()) {
            const std::uint32_t v = circuit.nodes()[id].aagVar;
            out << (v << 1u) << '\n';
        }
        for (const Literal po : circuit.primaryOutputs()) {
            out << po.raw() << '\n';
        }
        for (const NodeId id : order) {
            const Node& node = circuit.nodes()[id];
            if (!node.isAnd()) {
                continue;
            }
            const auto& in = node.andInputs();
            out << (node.aagVar << 1u) << ' ' << in.left.raw() << ' ' << in.right.raw() << '\n';
        }
        for (std::size_t i = 0; i < numInputs; ++i) {
            const auto& symbol = circuit.nodes()[circuit.primaryInputIds()[i]].symbol;
            if (symbol) {
                out << 'i' << i << ' ' << *symbol << '\n';
            }
        }
        for (std::size_t i = 0; i < numOutputs; ++i) {
            if (const auto& symbol = circuit.outputSymbols()[i]) {
                out << 'o' << i << ' ' << *symbol << '\n';
            }
        }
        if (circuit.comment()) {
            out << "c\n" << *circuit.comment() << '\n';
        }
        return;
    }

    // Compact sequential/hole-free re-indexing: M = I + L + A,
    // true PIs = 1..I, latches Q = I+1..I+L, ANDs = I+L+1..M in topological order.
    std::vector<std::uint32_t> nodeToVar(circuit.nodes().size(), 0u);
    std::uint32_t nextVar = 0u;
    for (std::size_t i = 0; i < numInputs; ++i) {
        nodeToVar[circuit.primaryInputIds()[i]] = ++nextVar;
    }
    for (std::size_t l = 0; l < numLatches; ++l) {
        nodeToVar[circuit.primaryInputIds()[numInputs + l]] = ++nextVar;
    }
    std::vector<NodeId> andOrder;
    andOrder.reserve(st.andGates);
    for (const NodeId id : order) {
        if (!circuit.nodes()[id].isAnd()) {
            continue;
        }
        nodeToVar[id] = ++nextVar;
        andOrder.push_back(id);
    }

    const auto mapLiteral = [&](Literal lit) -> std::uint32_t {
        if (lit.isConstant()) {
            return lit.raw();
        }
        const NodeId driver = circuit.findNodeByAigVar(lit.variable());
        if (driver == kInvalidNodeId || nodeToVar[driver] == 0u) {
            throw std::runtime_error("AagWriter: unmapped literal variable");
        }
        return (nodeToVar[driver] << 1u) | (lit.inverted() ? 1u : 0u);
    };

    const std::uint32_t maxVar = static_cast<std::uint32_t>(numInputs + numLatches + andOrder.size());
    out << "aag " << maxVar << ' ' << numInputs << ' ' << numLatches << ' ' << numOutputs << ' '
        << andOrder.size() << '\n';

    for (std::size_t i = 0; i < numInputs; ++i) {
        out << (nodeToVar[circuit.primaryInputIds()[i]] << 1u) << '\n';
    }
    for (std::size_t l = 0; l < numLatches; ++l) {
        const auto& latch = boundary.latches[l];
        const std::uint32_t qLit = nodeToVar[circuit.primaryInputIds()[numInputs + l]] << 1u;
        const std::uint32_t dLit = mapLiteral(circuit.primaryOutputs()[latch.dPoIndex]);
        out << qLit << ' ' << dLit;
        if (latch.init == AigerLatchInit::One) {
            out << " 1";
        } else if (latch.init == AigerLatchInit::Undefined) {
            out << ' ' << qLit;
        }
        out << '\n';
    }
    for (std::size_t o = 0; o < numOutputs; ++o) {
        out << mapLiteral(circuit.primaryOutputs()[o]) << '\n';
    }
    for (const NodeId id : andOrder) {
        const auto& in = circuit.nodes()[id].andInputs();
        std::uint32_t r0 = mapLiteral(in.left);
        std::uint32_t r1 = mapLiteral(in.right);
        if (r0 < r1) {
            std::swap(r0, r1);
        }
        out << (nodeToVar[id] << 1u) << ' ' << r0 << ' ' << r1 << '\n';
    }

    for (std::size_t i = 0; i < numInputs; ++i) {
        const auto& symbol = circuit.nodes()[circuit.primaryInputIds()[i]].symbol;
        if (symbol) {
            out << 'i' << i << ' ' << *symbol << '\n';
        }
    }
    for (std::size_t l = 0; l < numLatches; ++l) {
        if (const auto& symbol = boundary.latches[l].symbol) {
            out << 'l' << l << ' ' << *symbol << '\n';
        }
    }
    for (std::size_t o = 0; o < numOutputs; ++o) {
        if (const auto& symbol = circuit.outputSymbols()[o]) {
            out << 'o' << o << ' ' << *symbol << '\n';
        }
    }
    if (circuit.comment()) {
        out << "c\n" << *circuit.comment() << '\n';
    }
}

std::string AagWriter::writeString(const Circuit& circuit) {
    std::ostringstream out;
    write(circuit, out);
    return out.str();
}

void AagWriter::writeFile(const Circuit& circuit, const std::string& path) {
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot write '" + path + "'");
    }
    write(circuit, file);
    file.close();
    if (!file) {
        throw std::runtime_error("cannot finish writing '" + path + "'");
    }
}

}  // namespace satrar::aig
