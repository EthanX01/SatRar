#pragma once

#include "satrar/aig/Circuit.hpp"

#include <cstdint>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace satrar::rar {

enum class EquivalenceVerdict {
    Equivalent,
    NotEquivalent,
    Unknown,
    Timeout,
    BackendError,
    InvalidInput,
    Error,
};

[[nodiscard]] const char* equivalenceVerdictName(EquivalenceVerdict verdict) noexcept;

struct EquivalenceResult {
    EquivalenceVerdict verdict = EquivalenceVerdict::Error;
    std::string message;
    double elapsedSeconds = 0.0;
    double aigerWriteSeconds = 0.0;
    double abcRunSeconds = 0.0;
    std::vector<bool> counterexamplePi;
    bool counterexampleReplayOk = false;
    std::optional<std::size_t> differingOutput;
};

struct CircuitPair {
    const aig::Circuit* left = nullptr;
    const aig::Circuit* right = nullptr;
    const std::string* leftAiger = nullptr;
    const std::string* rightAiger = nullptr;
};

/// ABC `&cec` is the only equivalence proof. Search stays on the gate-native solver.
/// checkAll sends every pair to one ABC process.
class EquivalenceChecker {
public:
    EquivalenceChecker();
    explicit EquivalenceChecker(std::filesystem::path abcExecutable);

    [[nodiscard]] bool available() const;
    [[nodiscard]] static std::string serializeBinaryAiger(const aig::Circuit& circuit);
    [[nodiscard]] EquivalenceResult check(const aig::Circuit& golden, const aig::Circuit& candidate,
                                          std::optional<std::uint32_t> timeoutSeconds =
                                              std::nullopt,
                                          std::optional<std::chrono::steady_clock::time_point> deadline =
                                              std::nullopt) const;
    [[nodiscard]] std::vector<EquivalenceResult> checkAll(
        const std::vector<CircuitPair>& pairs,
        std::optional<std::uint32_t> timeoutSeconds = std::nullopt,
        std::optional<std::chrono::steady_clock::time_point> deadline = std::nullopt) const;

private:
    std::filesystem::path abc_;
};

}  // namespace satrar::rar
