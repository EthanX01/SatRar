#pragma once

#include "satrar/aig/Circuit.hpp"

#include <cstdint>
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
    std::vector<bool> counterexamplePi;
    bool counterexampleReplayOk = false;
    std::optional<std::size_t> differingOutput;
};

/// ABC `&cec` is the only equivalence proof. Search stays on the gate-native solver.
class EquivalenceChecker {
public:
    EquivalenceChecker();
    explicit EquivalenceChecker(std::filesystem::path abcExecutable);

    [[nodiscard]] bool available() const;
    [[nodiscard]] EquivalenceResult check(const aig::Circuit& golden, const aig::Circuit& candidate,
                                          std::optional<std::uint32_t> timeoutSeconds =
                                              std::nullopt) const;

private:
    std::filesystem::path abc_;
};

}  // namespace satrar::rar
