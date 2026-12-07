#include "satrar/aig/BenchParser.hpp"

#include <cctype>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace satrar::aig {
namespace {

std::string trim(std::string text) {
    std::size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string lower(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string inside(const std::string& text) {
    const auto open = text.find('(');
    const auto close = text.rfind(')');
    if (open == std::string::npos || close == std::string::npos || close < open) {
        throw std::runtime_error("bench statement is missing parentheses: " + text);
    }
    return trim(text.substr(open + 1, close - open - 1));
}

std::vector<std::string> splitArgs(const std::string& text) {
    std::vector<std::string> args;
    std::string current;
    for (const char ch : text) {
        if (ch == ',') {
            const auto name = trim(current);
            if (name.empty()) {
                throw std::runtime_error("bench gate has an empty input");
            }
            args.push_back(name);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    const auto name = trim(current);
    if (!name.empty()) {
        args.push_back(name);
    }
    return args;
}

}  // namespace

Circuit BenchParser::parse(const std::string& text) {
    struct Gate {
        std::string output;
        GateKind kind = GateKind::And;
        std::vector<std::string> inputs;
    };
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    std::vector<std::string> stateInputs;
    std::vector<std::string> nextStates;
    std::vector<Gate> gates;
    std::unordered_set<std::string> defined;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const auto comment = line.find('#');
        if (comment != std::string::npos) {
            line = line.substr(0, comment);
        }
        line = trim(line);
        if (line.empty()) {
            continue;
        }
        const auto head = lower(line.substr(0, line.find('(')));
        if (head == "input") {
            inputs.push_back(inside(line));
            continue;
        }
        if (head == "output") {
            outputs.push_back(inside(line));
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            throw std::runtime_error("unrecognized bench line: " + line);
        }
        const auto lhs = trim(line.substr(0, eq));
        const auto rhs = trim(line.substr(eq + 1));
        const auto kindName = lower(trim(rhs.substr(0, rhs.find('('))));
        const auto args = splitArgs(inside(rhs));
        if (kindName == "dff") {
            if (args.size() != 1) {
                throw std::runtime_error("DFF requires one data input: " + line);
            }
            stateInputs.push_back(lhs);
            nextStates.push_back(args[0]);
            continue;
        }
        Gate gate;
        gate.output = lhs;
        if (kindName == "and") gate.kind = GateKind::And;
        else if (kindName == "nand") gate.kind = GateKind::Nand;
        else if (kindName == "or") gate.kind = GateKind::Or;
        else if (kindName == "nor") gate.kind = GateKind::Nor;
        else if (kindName == "xor") gate.kind = GateKind::Xor;
        else if (kindName == "xnor") gate.kind = GateKind::Xnor;
        else if (kindName == "not") gate.kind = GateKind::Not;
        else if (kindName == "buf" || kindName == "buff") gate.kind = GateKind::Buf;
        else throw std::runtime_error("unsupported bench gate: " + kindName);
        gate.inputs = args;
        if (!defined.insert(lhs).second) {
            throw std::runtime_error("duplicate bench net: " + lhs);
        }
        gates.push_back(std::move(gate));
    }

    std::unordered_map<std::string, std::vector<std::string>> fans;
    std::unordered_map<std::string, std::size_t> pending;
    for (const auto& gate : gates) {
        for (const auto& input : gate.inputs) {
            if (defined.count(input) != 0) {
                fans[input].push_back(gate.output);
                ++pending[gate.output];
            }
        }
    }
    std::vector<std::string> ready;
    for (const auto& gate : gates) {
        if (pending[gate.output] == 0) {
            ready.push_back(gate.output);
        }
    }
    std::unordered_map<std::string, const Gate*> byName;
    for (const auto& gate : gates) {
        byName.emplace(gate.output, &gate);
    }
    std::vector<const Gate*> ordered;
    for (std::size_t at = 0; at < ready.size(); ++at) {
        const auto* gate = byName.at(ready[at]);
        ordered.push_back(gate);
        for (const auto& user : fans[gate->output]) {
            if (--pending[user] == 0) {
                ready.push_back(user);
            }
        }
    }
    if (ordered.size() != gates.size()) {
        throw std::runtime_error("bench netlist has a combinational cycle");
    }

    Circuit circuit;
    circuit.addConstantNode(false);
    circuit.addConstantNode(true);
    std::unordered_map<std::string, std::uint32_t> vars;
    std::uint32_t next = 1;
    const auto addPi = [&](const std::string& name) {
        if (!vars.emplace(name, next).second) {
            return;
        }
        circuit.addPrimaryInput(next, name);
        ++next;
    };
    for (const auto& name : inputs) {
        addPi(name);
    }
    for (const auto& name : stateInputs) {
        addPi(name);
    }
    for (const auto* gate : ordered) {
        std::vector<Literal> edges;
        for (const auto& input : gate->inputs) {
            if (input == "CONST0") {
                edges.push_back(Literal(0));
                continue;
            }
            if (input == "CONST1") {
                edges.push_back(Literal(1));
                continue;
            }
            const auto found = vars.find(input);
            if (found == vars.end()) {
                throw std::runtime_error("bench input is not driven: " + input);
            }
            edges.push_back(Literal::fromVariable(found->second));
        }
        if (!vars.emplace(gate->output, next).second) {
            throw std::runtime_error("bench net is both a gate and a primary input: " + gate->output);
        }
        const auto id = circuit.addLogicGate(next, gate->kind, std::move(edges));
        circuit.setNodeSymbol(id, gate->output);
        ++next;
    }
    BenchBoundary boundary;
    boundary.inputs = inputs;
    std::unordered_map<std::string, std::size_t> poIndex;
    const auto ensurePo = [&](const std::string& name) {
        const auto found = poIndex.find(name);
        if (found != poIndex.end()) return found->second;
        const auto variable = vars.find(name);
        if (variable == vars.end()) {
            throw std::runtime_error("bench output is not driven: " + name);
        }
        circuit.addPrimaryOutput(Literal::fromVariable(variable->second), name);
        const auto index = circuit.primaryOutputs().size() - 1;
        poIndex.emplace(name, index);
        return index;
    };
    for (const auto& name : outputs) {
        boundary.outputs.push_back({name, ensurePo(name)});
    }
    if (stateInputs.size() != nextStates.size()) {
        throw std::runtime_error("bench flip-flop outputs and inputs differ");
    }
    for (std::size_t index = 0; index < stateInputs.size(); ++index) {
        boundary.flipFlops.push_back({stateInputs[index], nextStates[index], ensurePo(nextStates[index])});
    }
    circuit.setBenchBoundary(std::move(boundary));
    circuit.validate();
    return circuit;
}

Circuit BenchParser::parseFile(const std::string& path) {
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("cannot open bench file '" + path + "'");
    }
    std::ostringstream text;
    text << file.rdbuf();
    return parse(text.str());
}

}  // namespace satrar::aig
