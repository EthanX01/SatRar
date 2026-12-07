#include "satrar/aig/BenchWriter.hpp"

#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace satrar::aig {
namespace {

const char* kindText(GateKind kind) {
    switch (kind) {
        case GateKind::And: return "AND";
        case GateKind::Nand: return "NAND";
        case GateKind::Or: return "OR";
        case GateKind::Nor: return "NOR";
        case GateKind::Xor: return "XOR";
        case GateKind::Xnor: return "XNOR";
        case GateKind::Not: return "NOT";
        case GateKind::Buf: return "BUF";
    }
    return "BUF";
}

struct Emitted {
    std::string text;
    std::size_t gates = 0;
};

std::string baseName(const Circuit& circuit, std::uint32_t variable) {
    const auto id = circuit.findNodeByAigVar(variable);
    if (id == kInvalidNodeId) return "g" + std::to_string(variable);
    const auto& symbol = circuit.nodes()[id].symbol;
    if (symbol && !symbol->empty()) return *symbol;
    return "g" + std::to_string(variable);
}

Emitted emit(const Circuit& circuit, bool render) {
    if (circuit.benchBoundary().inputs.empty() && circuit.benchBoundary().outputs.empty() &&
        circuit.benchBoundary().flipFlops.empty()) {
        throw std::runtime_error("circuit has no BENCH boundary");
    }
    std::unordered_set<std::string> reserved;
    std::unordered_set<std::string> redirected;
    const auto reservePort = [&](const std::string& port, std::size_t index) {
        reserved.insert(port);
        const auto edge = circuit.primaryOutputs().at(index);
        if (edge.isConstant() || edge.inverted() || baseName(circuit, edge.variable()) != port) {
            redirected.insert(port);
        }
    };
    for (const auto& port : circuit.benchBoundary().outputs) reservePort(port.name, port.poIndex);
    for (const auto& flop : circuit.benchBoundary().flipFlops) reservePort(flop.d, flop.dPoIndex);
    for (const auto& node : circuit.nodes()) {
        if (!node.isConstant()) reserved.insert(baseName(circuit, node.aagVar));
    }
    const auto uniqueName = [&](std::string name) {
        while (!reserved.insert(name).second) name += '_';
        return name;
    };
    std::unordered_map<std::uint32_t, std::string> renamed;
    for (const auto& node : circuit.nodes()) {
        if (!node.isLogic()) continue;
        const auto name = baseName(circuit, node.aagVar);
        if (redirected.count(name) != 0) renamed.emplace(node.aagVar, uniqueName("satrar_internal_" + name));
    }
    const auto nameOf = [&](std::uint32_t var) {
        const auto entry = renamed.find(var);
        return entry == renamed.end() ? baseName(circuit, var) : entry->second;
    };
    std::map<std::uint32_t, std::string> inversions;
    const auto note = [&](Literal lit) {
        if (!lit.isConstant() && lit.inverted()) inversions.try_emplace(lit.variable());
    };
    std::size_t gates = 0;
    for (const auto& node : circuit.nodes()) {
        if (!node.isLogic()) continue;
        ++gates;
        for (const auto edge : node.inputLiterals()) note(edge);
    }
    for (const auto output : circuit.primaryOutputs()) note(output);
    gates += inversions.size();

    std::ostringstream out;
    for (const auto& name : circuit.benchBoundary().inputs) {
        if (render) out << "INPUT(" << name << ")\n";
    }
    for (const auto& output : circuit.benchBoundary().outputs) {
        if (render) out << "OUTPUT(" << output.name << ")\n";
    }
    for (auto& [variable, symbol] : inversions) {
        const auto name = nameOf(variable);
        symbol = uniqueName("inv_" + name);
        if (render) out << symbol << " = NOT(" << name << ")\n";
    }
    const auto wire = [&](Literal lit) {
        if (lit.isConstant()) return std::string(lit.valueIfConstant() ? "CONST1" : "CONST0");
        if (!lit.inverted()) return nameOf(lit.variable());
        return inversions.at(lit.variable());
    };
    if (render) for (const auto id : circuit.topologicalOrder()) {
        const auto& node = circuit.nodes()[id];
        if (!node.isLogic()) continue;
        out << nameOf(node.aagVar) << " = " << kindText(node.gateKind()) << '(';
        const auto inputs = node.inputLiterals();
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            if (i != 0) out << ", ";
            out << wire(inputs[i]);
        }
        out << ")\n";
    }
    std::unordered_set<std::string> aliased;
    const auto alias = [&](const std::string& port, Literal lit) {
        const auto driver = wire(lit);
        if (driver == port || !aliased.insert(port).second) return;
        if (render) out << port << " = BUF(" << driver << ")\n";
        ++gates;
    };
    for (const auto& output : circuit.benchBoundary().outputs) {
        alias(output.name, circuit.primaryOutputs().at(output.poIndex));
    }
    for (const auto& flop : circuit.benchBoundary().flipFlops) {
        alias(flop.d, circuit.primaryOutputs().at(flop.dPoIndex));
        if (render) out << flop.q << " = DFF(" << flop.d << ")\n";
    }
    return {out.str(), gates};
}

}  // namespace

std::string BenchWriter::write(const Circuit& circuit) { return emit(circuit, true).text; }

std::size_t BenchWriter::gateCount(const Circuit& circuit) {
    if (circuit.benchBoundary().inputs.empty() && circuit.benchBoundary().outputs.empty() &&
        circuit.benchBoundary().flipFlops.empty()) {
        throw std::runtime_error("circuit has no BENCH boundary");
    }
    const auto& nodes = circuit.nodes();
    std::vector<std::uint8_t> invertedNode(nodes.size(), 0u);
    std::unordered_set<std::uint32_t> invertedUnknown;
    std::size_t gates = 0;
    const auto note = [&](Literal lit) {
        if (lit.isConstant() || !lit.inverted()) return;
        const auto id = circuit.findNodeByAigVar(lit.variable());
        if (id != kInvalidNodeId) {
            if (!invertedNode[id]) {
                invertedNode[id] = 1u;
                ++gates;
            }
        } else if (invertedUnknown.insert(lit.variable()).second) {
            ++gates;
        }
    };
    for (const auto& node : nodes) {
        if (!node.isLogic()) continue;
        ++gates;
        for (const auto edge : node.inputLiterals()) note(edge);
    }
    for (const auto output : circuit.primaryOutputs()) note(output);

    std::unordered_set<std::string> redirected;
    const auto reservePort = [&](const std::string& port, std::size_t index) {
        const auto edge = circuit.primaryOutputs().at(index);
        if (edge.isConstant() || edge.inverted()) {
            redirected.insert(port);
            return;
        }
        const auto id = circuit.findNodeByAigVar(edge.variable());
        if (id != kInvalidNodeId && nodes[id].symbol && !nodes[id].symbol->empty()) {
            if (*nodes[id].symbol != port) redirected.insert(port);
        } else if ("g" + std::to_string(edge.variable()) != port) {
            redirected.insert(port);
        }
    };
    for (const auto& port : circuit.benchBoundary().outputs) reservePort(port.name, port.poIndex);
    for (const auto& flop : circuit.benchBoundary().flipFlops) reservePort(flop.d, flop.dPoIndex);

    std::unordered_set<std::string> aliased;
    const auto alias = [&](const std::string& port, Literal lit) {
        bool matches = false;
        if (lit.isConstant()) {
            matches = (port == (lit.valueIfConstant() ? "CONST1" : "CONST0"));
        } else if (!lit.inverted()) {
            const auto id = circuit.findNodeByAigVar(lit.variable());
            const bool hasSym = id != kInvalidNodeId && nodes[id].symbol && !nodes[id].symbol->empty();
            const bool isLogic = id != kInvalidNodeId && nodes[id].isLogic();
            if (hasSym) {
                const auto& sym = *nodes[id].symbol;
                matches = !(isLogic && redirected.count(sym) != 0) && (sym == port);
            } else {
                const auto fallback = "g" + std::to_string(lit.variable());
                matches = !(isLogic && redirected.count(fallback) != 0) && (fallback == port);
            }
        }
        if (!matches && aliased.insert(port).second) ++gates;
    };
    for (const auto& output : circuit.benchBoundary().outputs) {
        alias(output.name, circuit.primaryOutputs().at(output.poIndex));
    }
    for (const auto& flop : circuit.benchBoundary().flipFlops) {
        alias(flop.d, circuit.primaryOutputs().at(flop.dPoIndex));
    }
    return gates;
}

void BenchWriter::writeFile(const Circuit& circuit, const std::string& path) {
    std::ofstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot write '" + path + "'");
    file << write(circuit);
    if (!file) throw std::runtime_error("cannot write '" + path + "'");
}

}  // namespace satrar::aig
