#include "satrar/rar/EquivalenceChecker.hpp"

#include "satrar/sat/TempDirectory.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <unordered_map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace satrar::rar {
namespace {

void appendDelta(std::string& out, std::uint32_t value) {
    while (value & ~0x7Fu) {
        out.push_back(static_cast<char>((value & 0x7Fu) | 0x80u));
        value >>= 7;
    }
    out.push_back(static_cast<char>(value));
}

std::string binaryAiger(const aig::Circuit& circuit) {
    std::unordered_map<std::uint32_t, std::uint32_t> variables;
    const auto inputs = static_cast<std::uint32_t>(circuit.primaryInputIds().size());
    for (std::uint32_t index = 0; index < inputs; ++index) {
        variables.emplace(circuit.nodes()[circuit.primaryInputIds()[index]].aagVar, index + 1);
    }
    const auto mapped = [&](aig::Literal lit) {
        if (lit.isConstant()) return lit.raw();
        const auto found = variables.find(lit.variable());
        if (found == variables.end()) {
            throw std::runtime_error("AIG literal is used before its gate is defined");
        }
        return (found->second << 1u) | (lit.inverted() ? 1u : 0u);
    };
    struct Gate {
        std::uint32_t lhs = 0;
        std::uint32_t larger = 0;
        std::uint32_t smaller = 0;
    };
    std::vector<Gate> gates;
    std::uint32_t next = inputs + 1;
    for (const auto id : circuit.topologicalOrder()) {
        const auto& node = circuit.nodes()[id];
        if (!node.isAnd()) continue;
        const auto left = mapped(node.andInputs().left);
        const auto right = mapped(node.andInputs().right);
        variables.emplace(node.aagVar, next);
        const auto larger = std::max(left, right);
        const auto smaller = std::min(left, right);
        const auto lhs = next * 2u;
        if (lhs <= larger) throw std::runtime_error("AND gate is not in topological order");
        gates.push_back({lhs, larger, smaller});
        ++next;
    }
    std::vector<std::uint32_t> outputs;
    for (const auto output : circuit.primaryOutputs()) outputs.push_back(mapped(output));
    const auto ands = static_cast<std::uint32_t>(gates.size());
    std::string bytes = "aig " + std::to_string(inputs + ands) + " " + std::to_string(inputs) + " 0 " +
                        std::to_string(outputs.size()) + " " + std::to_string(ands) + "\n";
    for (const auto lit : outputs) bytes += std::to_string(lit) + "\n";
    for (const auto& gate : gates) {
        appendDelta(bytes, gate.lhs - gate.larger);
        appendDelta(bytes, gate.larger - gate.smaller);
    }
    for (std::uint32_t index = 0; index < inputs; ++index) {
        bytes += "i" + std::to_string(index) + " i" + std::to_string(index) + "\n";
    }
    for (std::size_t index = 0; index < outputs.size(); ++index) {
        bytes += "o" + std::to_string(index) + " o" + std::to_string(index) + "\n";
    }
    bytes += "c\nsatrar\n";
    return bytes;
}

std::filesystem::path defaultAbc() {
    if (const char* configured = std::getenv("SATRAR_ABC_EXE"); configured != nullptr && *configured != '\0') {
        return configured;
    }
#ifdef SATRAR_CONFIGURED_ABC
    if (std::filesystem::is_regular_file(SATRAR_CONFIGURED_ABC)) return SATRAR_CONFIGURED_ABC;
#endif
    return {};
}

bool runAbc(const std::filesystem::path& executable, const std::filesystem::path& directory,
            std::uint32_t timeoutSeconds, int& exitCode) {
#ifdef _WIN32
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const auto logPath = directory / "abc.log";
    const auto output = CreateFileW(logPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) return false;
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    info.dwFlags = STARTF_USESTDHANDLES;
    info.hStdInput = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    info.hStdOutput = info.hStdError = output;
    PROCESS_INFORMATION process{};
    auto command = L"\"" + executable.wstring() + L"\" -s -f script.abc";
    const auto started = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, directory.c_str(), &info, &process);
    CloseHandle(output);
    if (info.hStdInput != INVALID_HANDLE_VALUE) CloseHandle(info.hStdInput);
    if (!started) return false;
    const auto waited = WaitForSingleObject(process.hProcess, timeoutSeconds * 1000u);
    if (waited == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 2000);
        CloseHandle(process.hProcess);
        CloseHandle(process.hThread);
        exitCode = -1;
        return false;
    }
    DWORD status = 1;
    GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    exitCode = static_cast<int>(status);
    return true;
#else
    (void)executable;
    (void)directory;
    (void)timeoutSeconds;
    exitCode = 1;
    return false;
#endif
}

enum class AbcAnswer { Equivalent, NotEquivalent, Undecided, Error };

AbcAnswer readLog(const std::filesystem::path& log, std::vector<std::optional<bool>>& inputs) {
    std::ifstream file(log);
    std::string text;
    std::string line;
    int conclusions = 0;
    bool error = false;
    AbcAnswer answer = AbcAnswer::Undecided;
    const std::regex pattern("i(\\d+)\\s*=\\s*1'h([01])");
    while (std::getline(file, line)) {
        text += line;
        text.push_back('\n');
        std::string folded = line;
        for (char& ch : folded) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (folded.find("networks are not equivalent") != std::string::npos) {
            ++conclusions;
            answer = AbcAnswer::NotEquivalent;
        } else if (folded.find("networks are equivalent") != std::string::npos) {
            ++conclusions;
            answer = AbcAnswer::Equivalent;
        } else if (folded.find("undecided") != std::string::npos) {
            ++conclusions;
            answer = AbcAnswer::Undecided;
        }
        if (folded.find("error:") != std::string::npos || folded.find("cannot open") != std::string::npos) {
            error = true;
        }
    }
    if (error || conclusions != 1) return AbcAnswer::Error;
    if (answer == AbcAnswer::NotEquivalent) {
        for (std::sregex_iterator match(text.begin(), text.end(), pattern), done; match != done; ++match) {
            const auto index = std::stoul((*match)[1].str());
            if (inputs.size() <= index) inputs.resize(index + 1);
            inputs[index] = (*match)[2].str() == "1";
        }
    }
    return answer;
}

}  // namespace

const char* equivalenceVerdictName(EquivalenceVerdict verdict) noexcept {
    switch (verdict) {
        case EquivalenceVerdict::Equivalent: return "equivalent";
        case EquivalenceVerdict::NotEquivalent: return "not_equivalent";
        case EquivalenceVerdict::Unknown: return "unknown";
        case EquivalenceVerdict::Timeout: return "timeout";
        case EquivalenceVerdict::BackendError: return "backend_error";
        case EquivalenceVerdict::InvalidInput: return "invalid_input";
        case EquivalenceVerdict::Error: return "error";
    }
    return "error";
}

EquivalenceChecker::EquivalenceChecker() : abc_(defaultAbc()) {}
EquivalenceChecker::EquivalenceChecker(std::filesystem::path abcExecutable) : abc_(std::move(abcExecutable)) {}

bool EquivalenceChecker::available() const { return std::filesystem::is_regular_file(abc_); }

EquivalenceResult EquivalenceChecker::check(const aig::Circuit& golden, const aig::Circuit& candidate,
                                            std::optional<std::uint32_t> timeoutSeconds) const {
    EquivalenceResult result;
    const auto started = std::chrono::steady_clock::now();
    const auto finish = [&] {
        result.elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        return result;
    };
    if (golden.primaryInputIds().size() != candidate.primaryInputIds().size() ||
        golden.primaryOutputs().size() != candidate.primaryOutputs().size()) {
        result.verdict = EquivalenceVerdict::InvalidInput;
        result.message = "circuit interfaces differ";
        return finish();
    }
    if (!available()) {
        result.verdict = EquivalenceVerdict::BackendError;
        result.message = "ABC unavailable";
        return finish();
    }
    try {
        const sat::TempDirectory directory;
        {
            std::ofstream left(directory.path() / "left.aig", std::ios::binary);
            std::ofstream right(directory.path() / "right.aig", std::ios::binary);
            std::ofstream script(directory.path() / "script.abc", std::ios::binary);
            left << binaryAiger(golden);
            right << binaryAiger(candidate);
            const auto seconds = std::max<std::uint32_t>(timeoutSeconds.value_or(30), 1);
            script << "&cec -T " << seconds << " left.aig right.aig\nquit\n";
            if (!left || !right || !script) throw std::runtime_error("cannot write ABC inputs");
        }
        int exitCode = 0;
        const auto seconds = std::max<std::uint32_t>(timeoutSeconds.value_or(30), 1);
        const auto finished = runAbc(abc_, directory.path(), seconds + 15, exitCode);
        if (!finished && exitCode == -1) {
            result.verdict = EquivalenceVerdict::Timeout;
            result.message = "solver timeout";
            return finish();
        }
        if (!finished) {
            result.verdict = EquivalenceVerdict::BackendError;
            result.message = "cannot start ABC";
            return finish();
        }
        std::vector<std::optional<bool>> inputs;
        switch (readLog(directory.path() / "abc.log", inputs)) {
            case AbcAnswer::Equivalent:
                result.verdict = EquivalenceVerdict::Equivalent;
                result.message = "ABC equivalent";
                return finish();
            case AbcAnswer::Undecided:
                result.verdict = EquivalenceVerdict::Unknown;
                result.message = "ABC undecided";
                return finish();
            case AbcAnswer::Error:
                result.verdict = EquivalenceVerdict::BackendError;
                result.message = "ABC produced no usable result";
                return finish();
            case AbcAnswer::NotEquivalent:
                break;
        }
        result.counterexamplePi.assign(golden.primaryInputIds().size(), false);
        for (std::size_t index = 0; index < inputs.size() && index < result.counterexamplePi.size(); ++index) {
            if (inputs[index]) result.counterexamplePi[index] = *inputs[index];
        }
        const auto left = golden.evaluate(result.counterexamplePi);
        const auto right = candidate.evaluate(result.counterexamplePi);
        for (std::size_t index = 0; index < left.size() && index < right.size(); ++index) {
            if (left[index] == right[index]) continue;
            result.verdict = EquivalenceVerdict::NotEquivalent;
            result.counterexampleReplayOk = true;
            result.differingOutput = index;
            result.message = "ABC not equivalent";
            return finish();
        }
        result.verdict = EquivalenceVerdict::BackendError;
        result.message = "abc_cex_mismatch";
        return finish();
    } catch (const std::exception& ex) {
        result.verdict = EquivalenceVerdict::InvalidInput;
        result.message = ex.what();
        return finish();
    }
}

}  // namespace satrar::rar
