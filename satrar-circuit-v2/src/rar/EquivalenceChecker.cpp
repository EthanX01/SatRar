#include "satrar/rar/EquivalenceChecker.hpp"

#include "satrar/sat/TempDirectory.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <regex>
#include <sstream>
#include <thread>
#include <unordered_map>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace satrar::rar {
namespace {

void appendUInt(std::string& out, std::uint64_t value) {
    char buf[24];
    int len = 0;
    do {
        buf[len++] = static_cast<char>('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (len > 0) {
        out.push_back(buf[--len]);
    }
}

void appendDelta(std::string& out, std::uint32_t value) {
    while (value & ~0x7Fu) {
        out.push_back(static_cast<char>((value & 0x7Fu) | 0x80u));
        value >>= 7;
    }
    out.push_back(static_cast<char>(value));
}

std::string binaryAiger(const aig::Circuit& circuit) {
    const auto& nodes = circuit.nodes();
    const auto inputs = static_cast<std::uint32_t>(circuit.primaryInputIds().size());
    constexpr std::uint32_t kUnmapped = ~std::uint32_t{0};
    std::vector<std::uint32_t> mapped(nodes.size(), kUnmapped);
    if (circuit.constFalseId() < nodes.size()) mapped[circuit.constFalseId()] = 0u;
    if (circuit.constTrueId() < nodes.size()) mapped[circuit.constTrueId()] = 1u;
    for (std::uint32_t index = 0; index < inputs; ++index) {
        mapped[circuit.primaryInputIds()[index]] = (index + 1u) << 1u;
    }
    const auto resolve = [&](aig::Literal edge) -> std::uint32_t {
        if (edge.isConstant()) return edge.raw();
        const auto id = circuit.findNodeByAigVar(edge.variable());
        if (id >= nodes.size() || mapped[id] == kUnmapped) {
            throw std::runtime_error("AIG literal is used before its gate is defined");
        }
        return mapped[id] ^ (edge.inverted() ? 1u : 0u);
    };
    std::string deltaBytes;
    deltaBytes.reserve(nodes.size() * 3u);
    std::uint32_t next = inputs + 1u;
    std::uint32_t ands = 0u;
    const auto emitAnd = [&](std::uint32_t left, std::uint32_t right) -> std::uint32_t {
        if (left == 0u || right == 0u || left == (right ^ 1u)) return 0u;
        if (left == 1u || left == right) return right;
        if (right == 1u) return left;
        const auto larger = std::max(left, right);
        const auto smaller = std::min(left, right);
        const auto lhs = next * 2u;
        if (lhs <= larger) throw std::runtime_error("AND gate is not in topological order");
        appendDelta(deltaBytes, lhs - larger);
        appendDelta(deltaBytes, larger - smaller);
        ++next;
        ++ands;
        return lhs;
    };
    const auto emitAndRange = [&](const std::vector<std::uint32_t>& lits, bool invertEach) -> std::uint32_t {
        std::uint32_t acc = 1u;
        for (const auto lit : lits) {
            acc = emitAnd(acc, invertEach ? (lit ^ 1u) : lit);
        }
        return acc;
    };
    const auto emitXor = [&](std::uint32_t left, std::uint32_t right) -> std::uint32_t {
        const auto p = emitAnd(left, right ^ 1u);
        const auto q = emitAnd(left ^ 1u, right);
        return emitAnd(p ^ 1u, q ^ 1u) ^ 1u;
    };
    std::vector<std::uint32_t> gateInputs;
    gateInputs.reserve(8);
    for (const auto id : circuit.topologicalOrder()) {
        const auto& node = nodes[id];
        if (!node.isLogic()) continue;
        if (node.isAnd()) {
            const auto in = node.andInputs();
            mapped[id] = emitAnd(resolve(in.left), resolve(in.right));
            continue;
        }
        const auto rawInputs = node.inputLiterals();
        gateInputs.clear();
        for (const auto edge : rawInputs) gateInputs.push_back(resolve(edge));
        std::uint32_t out = 0u;
        switch (node.gateKind()) {
            case aig::GateKind::And:
                out = emitAndRange(gateInputs, false);
                break;
            case aig::GateKind::Nand:
                out = emitAndRange(gateInputs, false) ^ 1u;
                break;
            case aig::GateKind::Or:
                out = emitAndRange(gateInputs, true) ^ 1u;
                break;
            case aig::GateKind::Nor:
                out = emitAndRange(gateInputs, true);
                break;
            case aig::GateKind::Xor:
                out = gateInputs.at(0);
                for (std::size_t i = 1; i < gateInputs.size(); ++i) out = emitXor(out, gateInputs[i]);
                break;
            case aig::GateKind::Xnor:
                out = gateInputs.at(0);
                for (std::size_t i = 1; i < gateInputs.size(); ++i) out = emitXor(out, gateInputs[i]);
                out ^= 1u;
                break;
            case aig::GateKind::Not:
                out = gateInputs.at(0) ^ 1u;
                break;
            case aig::GateKind::Buf:
                out = gateInputs.at(0);
                break;
        }
        mapped[id] = out;
    }
    const auto& pos = circuit.primaryOutputs();
    std::vector<std::uint32_t> outputs;
    outputs.reserve(pos.size());
    for (const auto output : pos) outputs.push_back(resolve(output));

    std::string bytes;
    bytes.reserve(64u + outputs.size() * 12u + deltaBytes.size() + (inputs + outputs.size()) * 16u + 16u);
    bytes += "aig ";
    appendUInt(bytes, static_cast<std::uint64_t>(inputs) + ands);
    bytes.push_back(' ');
    appendUInt(bytes, inputs);
    bytes += " 0 ";
    appendUInt(bytes, outputs.size());
    bytes.push_back(' ');
    appendUInt(bytes, ands);
    bytes.push_back('\n');
    for (const auto lit : outputs) {
        appendUInt(bytes, lit);
        bytes.push_back('\n');
    }
    bytes += deltaBytes;
    for (std::uint32_t index = 0; index < inputs; ++index) {
        bytes.push_back('i');
        appendUInt(bytes, index);
        bytes += " i";
        appendUInt(bytes, index);
        bytes.push_back('\n');
    }
    for (std::size_t index = 0; index < outputs.size(); ++index) {
        bytes.push_back('o');
        appendUInt(bytes, index);
        bytes += " o";
        appendUInt(bytes, index);
        bytes.push_back('\n');
    }
    bytes += "c\nsatrar\n";
    return bytes;
}

std::filesystem::path defaultAbc() {
    if (const char* configured = std::getenv("SATRAR_ABC_EXE"); configured != nullptr && *configured != '\0') {
        return configured;
    }
#ifdef SATRAR_CONFIGURED_ABC
    std::error_code ignored;
    if (std::filesystem::is_regular_file(SATRAR_CONFIGURED_ABC, ignored)) return SATRAR_CONFIGURED_ABC;
#endif
    return {};
}

bool runAbc(const std::filesystem::path& executable, const std::filesystem::path& directory,
            std::uint32_t timeoutMilliseconds, int& exitCode) {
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
    const auto waited = WaitForSingleObject(process.hProcess, timeoutMilliseconds);
    if (waited == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 100);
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
    std::error_code ec;
    const auto resolved = executable.is_absolute() ? executable : std::filesystem::absolute(executable, ec);
    std::string bin = (ec ? executable : resolved).string();
    const std::string dir = directory.string();
    const std::string logPath = (directory / "abc.log").string();

    const int logFd = open(logPath.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (logFd < 0) {
        exitCode = 1;
        return false;
    }
    const int devNull = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (devNull < 0) {
        close(logFd);
        exitCode = 1;
        return false;
    }
    int execPipe[2] = {-1, -1};
    if (pipe(execPipe) != 0) {
        close(logFd);
        close(devNull);
        exitCode = 1;
        return false;
    }
    if (fcntl(execPipe[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(execPipe[1], F_SETFD, FD_CLOEXEC) != 0) {
        close(execPipe[0]);
        close(execPipe[1]);
        close(logFd);
        close(devNull);
        exitCode = 1;
        return false;
    }

    char argFlagS[] = "-s";
    char argFlagF[] = "-f";
    char argScript[] = "script.abc";
    char* const argv[] = {bin.data(), argFlagS, argFlagF, argScript, nullptr};

    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + std::chrono::milliseconds(timeoutMilliseconds);
    const pid_t pid = fork();
    if (pid == 0) {
        const auto failChild = [&](int err, int code) {
            const ssize_t ignored = write(execPipe[1], &err, sizeof(err));
            (void)ignored;
            _exit(code);
        };
        (void)setpgid(0, 0);
        close(execPipe[0]);
        int childLogFd = logFd;
        if (childLogFd == STDIN_FILENO) {
            childLogFd = fcntl(childLogFd, F_DUPFD_CLOEXEC, 3);
            if (childLogFd < 0) failChild(errno, 126);
        }
        if (devNull == STDIN_FILENO) {
            const int flags = fcntl(STDIN_FILENO, F_GETFD);
            if (flags < 0 || fcntl(STDIN_FILENO, F_SETFD, flags & ~FD_CLOEXEC) != 0) failChild(errno, 126);
        } else {
            if (dup2(devNull, STDIN_FILENO) < 0) failChild(errno, 126);
        }
        if (childLogFd == STDOUT_FILENO) {
            const int flags = fcntl(STDOUT_FILENO, F_GETFD);
            if (flags < 0 || fcntl(STDOUT_FILENO, F_SETFD, flags & ~FD_CLOEXEC) != 0) failChild(errno, 126);
        } else {
            if (dup2(childLogFd, STDOUT_FILENO) < 0) failChild(errno, 126);
        }
        if (childLogFd == STDERR_FILENO) {
            const int flags = fcntl(STDERR_FILENO, F_GETFD);
            if (flags < 0 || fcntl(STDERR_FILENO, F_SETFD, flags & ~FD_CLOEXEC) != 0) failChild(errno, 126);
        } else {
            if (dup2(childLogFd, STDERR_FILENO) < 0) failChild(errno, 126);
        }
        if (chdir(dir.c_str()) != 0) failChild(errno, 126);
        execv(bin.c_str(), argv);
        failChild(errno, 127);
    }

    close(logFd);
    close(devNull);
    close(execPipe[1]);
    if (pid < 0) {
        close(execPipe[0]);
        exitCode = 1;
        return false;
    }
    (void)setpgid(pid, pid);

    const auto killAndReap = [&](int code) {
        int status = 0;
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        exitCode = code;
        return false;
    };

    int childErrno = 0;
    std::size_t received = 0;
    auto* buffer = reinterpret_cast<char*>(&childErrno);
    while (received < sizeof(childErrno)) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            close(execPipe[0]);
            return killAndReap(-1);
        }
        const auto remainingMs = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        struct pollfd pfd{};
        pfd.fd = execPipe[0];
        pfd.events = POLLIN;
        const int ready = poll(&pfd, 1, static_cast<int>(std::min<long long>(remainingMs, 1000)));
        if (ready < 0) {
            if (errno == EINTR) continue;
            close(execPipe[0]);
            return killAndReap(1);
        }
        if (ready == 0) continue;
        const ssize_t count = read(execPipe[0], buffer + received, sizeof(childErrno) - received);
        if (count > 0) {
            received += static_cast<std::size_t>(count);
        } else if (count == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(execPipe[0]);
    if (received > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        exitCode = 1;
        return false;
    }

    int status = 0;
    for (;;) {
        const pid_t state = waitpid(pid, &status, WNOHANG);
        if (state == pid) {
            if (WIFEXITED(status)) {
                exitCode = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                exitCode = 128 + WTERMSIG(status);
            } else {
                exitCode = 1;
            }
            return true;
        }
        if (state < 0 && errno != EINTR) {
            return killAndReap(1);
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return killAndReap(-1);
        }
        const auto remaining = deadline - now;
        const auto pollDelay = (now - started) < std::chrono::milliseconds(50)
                                   ? std::chrono::milliseconds(1)
                                   : std::chrono::milliseconds(5);
        std::this_thread::sleep_for(remaining < pollDelay ? remaining : pollDelay);
    }
#endif
}

enum class AbcAnswer { Equivalent, NotEquivalent, Undecided, Error };

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || std::isspace(static_cast<unsigned char>(text.back())))) {
        text.pop_back();
    }
    std::size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    return text.substr(begin);
}

AbcAnswer classifyText(const std::string& text, std::vector<std::optional<bool>>& inputs, std::size_t maxInputs) {
    int conclusions = 0;
    bool error = false;
    AbcAnswer answer = AbcAnswer::Undecided;
    const std::regex pattern("i(\\d+)\\s*=\\s*1'h([01])");
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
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
            try {
                const auto index = std::stoull((*match)[1].str());
                if (index >= maxInputs) continue;
                if (inputs.size() <= index) inputs.resize(static_cast<std::size_t>(index) + 1);
                inputs[static_cast<std::size_t>(index)] = (*match)[2].str() == "1";
            } catch (...) {
                return AbcAnswer::Error;
            }
        }
    }
    return answer;
}

EquivalenceResult finishPair(AbcAnswer answer, const std::vector<std::optional<bool>>& inputs,
                             const aig::Circuit& leftCircuit, const aig::Circuit& rightCircuit) {
    EquivalenceResult result;
    switch (answer) {
        case AbcAnswer::Equivalent:
            result.verdict = EquivalenceVerdict::Equivalent;
            result.message = "ABC equivalent";
            return result;
        case AbcAnswer::Undecided:
            result.verdict = EquivalenceVerdict::Unknown;
            result.message = "ABC undecided";
            return result;
        case AbcAnswer::Error:
            result.verdict = EquivalenceVerdict::BackendError;
            result.message = "ABC produced no usable result";
            return result;
        case AbcAnswer::NotEquivalent:
            break;
    }
    result.counterexamplePi.assign(leftCircuit.primaryInputIds().size(), false);
    for (std::size_t index = 0; index < inputs.size() && index < result.counterexamplePi.size(); ++index) {
        if (inputs[index]) result.counterexamplePi[index] = *inputs[index];
    }
    const auto left = leftCircuit.evaluate(result.counterexamplePi);
    const auto right = rightCircuit.evaluate(result.counterexamplePi);
    for (std::size_t index = 0; index < left.size() && index < right.size(); ++index) {
        if (left[index] == right[index]) continue;
        result.verdict = EquivalenceVerdict::NotEquivalent;
        result.counterexampleReplayOk = true;
        result.differingOutput = index;
        result.message = "ABC not equivalent";
        return result;
    }
    result.verdict = EquivalenceVerdict::BackendError;
    result.message = "abc_cex_mismatch";
    return result;
}

bool parseMarker(const std::string& line, const char* prefix, std::size_t& id) {
    if (line.compare(0, std::char_traits<char>::length(prefix), prefix) != 0) return false;
    try {
        std::size_t used = 0;
        id = static_cast<std::size_t>(std::stoull(line.substr(std::char_traits<char>::length(prefix)), &used));
        return used > 0 && used == line.size() - std::char_traits<char>::length(prefix);
    } catch (...) {
        return false;
    }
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

bool EquivalenceChecker::available() const {
    std::error_code ignored;
    return !abc_.empty() && std::filesystem::is_regular_file(abc_, ignored);
}

std::string EquivalenceChecker::serializeBinaryAiger(const aig::Circuit& circuit) {
    return binaryAiger(circuit);
}

EquivalenceResult EquivalenceChecker::check(const aig::Circuit& golden, const aig::Circuit& candidate,
                                            std::optional<std::uint32_t> timeoutSeconds,
                                            std::optional<std::chrono::steady_clock::time_point> deadline) const {
    const auto results = checkAll({{&golden, &candidate}}, timeoutSeconds, deadline);
    if (results.empty()) {
        EquivalenceResult result;
        result.verdict = EquivalenceVerdict::Error;
        result.message = "empty CEC batch";
        return result;
    }
    return results.front();
}

std::vector<EquivalenceResult> EquivalenceChecker::checkAll(const std::vector<CircuitPair>& pairs,
                                                            std::optional<std::uint32_t> timeoutSeconds,
                                                            std::optional<std::chrono::steady_clock::time_point> deadline) const {
    std::vector<EquivalenceResult> results(pairs.size());
    if (pairs.empty()) return results;
    std::vector<std::size_t> scheduled;
    scheduled.reserve(pairs.size());
    for (std::size_t index = 0; index < pairs.size(); ++index) {
        const auto* left = pairs[index].left;
        const auto* right = pairs[index].right;
        if (left == nullptr || right == nullptr) {
            results[index].verdict = EquivalenceVerdict::InvalidInput;
            results[index].message = "missing circuit";
            continue;
        }
        if (left->primaryInputIds().size() != right->primaryInputIds().size() ||
            left->primaryOutputs().size() != right->primaryOutputs().size()) {
            results[index].verdict = EquivalenceVerdict::InvalidInput;
            results[index].message = "circuit interfaces differ";
            continue;
        }
        scheduled.push_back(index);
    }
    if (scheduled.empty()) return results;
    if (!available()) {
        for (const auto index : scheduled) {
            results[index].verdict = EquivalenceVerdict::BackendError;
            results[index].message = "ABC unavailable";
        }
        return results;
    }
    const auto started = std::chrono::steady_clock::now();
    double aigerWriteSeconds = 0.0;
    double abcRunSeconds = 0.0;
    const auto shareTime = [&] {
        const auto denom = static_cast<double>(scheduled.size());
        const auto elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() / denom;
        for (const auto index : scheduled) {
            results[index].elapsedSeconds = elapsed;
            results[index].aigerWriteSeconds = aigerWriteSeconds / denom;
            results[index].abcRunSeconds = abcRunSeconds / denom;
        }
    };
    const auto timeOut = [&] {
        for (const auto index : scheduled) {
            results[index].verdict = EquivalenceVerdict::Timeout;
            results[index].message = "solver timeout";
        }
        shareTime();
        return results;
    };
    if (deadline && std::chrono::steady_clock::now() >= *deadline) return timeOut();
    try {
        const sat::TempDirectory directory;
        const auto writeStart = std::chrono::steady_clock::now();
        std::unordered_map<const aig::Circuit*, std::string> files;
        std::size_t fileId = 0;
        const auto fileFor = [&](const aig::Circuit* circuit, const std::string* precomputed) {
            const auto found = files.find(circuit);
            if (found != files.end()) return found->second;
            const auto name = "n" + std::to_string(fileId++) + ".aig";
            std::ofstream output(directory.path() / name, std::ios::binary);
            if (precomputed != nullptr && !precomputed->empty()) {
                output.write(precomputed->data(), static_cast<std::streamsize>(precomputed->size()));
            } else {
                const auto bytes = binaryAiger(*circuit);
                output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            }
            if (!output) throw std::runtime_error("cannot write ABC inputs");
            files.emplace(circuit, name);
            return name;
        };
        const auto seconds = std::max<std::uint32_t>(timeoutSeconds.value_or(30), 1);
        {
            std::ofstream script(directory.path() / "script.abc", std::ios::binary);
            for (const auto index : scheduled) {
                if (deadline && std::chrono::steady_clock::now() >= *deadline) {
                    aigerWriteSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - writeStart).count();
                    return timeOut();
                }
                script << "echo SATRAR_BEGIN " << index << "\n&cec -T " << seconds << ' '
                       << fileFor(pairs[index].left, pairs[index].leftAiger) << ' '
                       << fileFor(pairs[index].right, pairs[index].rightAiger) << "\necho SATRAR_END "
                       << index << '\n';
            }
            script << "quit\n";
            if (!script) throw std::runtime_error("cannot write ABC inputs");
        }
        aigerWriteSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - writeStart).count();
        int exitCode = 0;
        auto budgetMilliseconds = std::min<std::uint64_t>(
            static_cast<std::uint64_t>(seconds) * scheduled.size() + 30, 36000) * 1000;
        if (deadline) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                *deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) return timeOut();
            budgetMilliseconds = std::min(budgetMilliseconds, static_cast<std::uint64_t>(remaining));
        }
        const auto abcStart = std::chrono::steady_clock::now();
        const auto finished = runAbc(abc_, directory.path(), static_cast<std::uint32_t>(budgetMilliseconds), exitCode);
        abcRunSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - abcStart).count();
        const bool outerTimeout = !finished && exitCode == -1;
        if (!finished && !outerTimeout) {
            for (const auto index : scheduled) {
                results[index].verdict = EquivalenceVerdict::BackendError;
                results[index].message = "cannot start ABC";
            }
            shareTime();
            return results;
        }
        struct Block {
            std::string text;
            bool closed = false;
        };
        std::vector<Block> blocks(pairs.size());
        std::optional<std::size_t> current;
        std::ifstream log(directory.path() / "abc.log");
        std::string line;
        while (std::getline(log, line)) {
            const auto text = trim(line);
            std::size_t id = 0;
            if (parseMarker(text, "SATRAR_BEGIN ", id) && id < blocks.size()) {
                current = id;
                blocks[id].text.clear();
                blocks[id].closed = false;
                continue;
            }
            if (parseMarker(text, "SATRAR_END ", id) && id < blocks.size()) {
                if (current && *current == id) blocks[id].closed = true;
                current.reset();
                continue;
            }
            if (current && *current < blocks.size()) {
                blocks[*current].text += text;
                blocks[*current].text.push_back('\n');
            }
        }
        for (const auto index : scheduled) {
            if (!blocks[index].closed) {
                results[index].verdict = outerTimeout ? EquivalenceVerdict::Timeout : EquivalenceVerdict::BackendError;
                results[index].message = outerTimeout ? "solver timeout" : "ABC produced no usable result";
                continue;
            }
            std::vector<std::optional<bool>> inputs;
            const auto answer = classifyText(blocks[index].text, inputs, pairs[index].left->primaryInputIds().size());
            auto decided = finishPair(answer, inputs, *pairs[index].left, *pairs[index].right);
            decided.elapsedSeconds = results[index].elapsedSeconds;
            results[index] = std::move(decided);
        }
        shareTime();
        return results;
    } catch (const std::exception& ex) {
        for (const auto index : scheduled) {
            if (results[index].verdict != EquivalenceVerdict::Error && !results[index].message.empty()) continue;
            results[index].verdict = EquivalenceVerdict::InvalidInput;
            results[index].message = ex.what();
        }
        shareTime();
        return results;
    }
}

}  // namespace satrar::rar
