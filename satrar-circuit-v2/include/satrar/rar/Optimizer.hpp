#pragma once

#include "satrar/aig/Circuit.hpp"

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>

namespace satrar::rar {

struct OptimizeOptions {
    enum class Alternatives { Wire, Gate, Both };
    enum class Policy { Greedy, Lookahead2 };
    enum class GateSearch { Full, Tiered, ShallowOnly };

    Alternatives alternatives = Alternatives::Wire;
    Policy policy = Policy::Greedy;
    GateSearch gateSearch = GateSearch::Full;
    /// Rank previews before the per-kind cap. Tiered and shallow-only searches always do this.
    bool rankAlternatives = false;
    bool cacheDominatorProjections = true;
    bool reserveZeroGainLookahead = true;
    /// Reserve a zero-gain first-step slot only when positive-gain moves are modest (best gain <= 1 or count < width).
    bool adaptiveZeroGainLookahead = false;
    /// Restrict zero-gain lookahead hop-2 pins strictly to causally triggered/touched gates (no unrelated queue samples).
    bool causalZeroLookahead = false;
    /// Fallback lookahead floor for negative-gain first-step moves (0 disables; e.g. -1 or -2 only triggers when paths is empty).
    int negativeLookaheadFloor = 0;
    /// Split remaining lookahead budget equally across remaining child slots instead of letting earlier positive children consume all time.
    bool equalLookaheadShare = false;
    /// Per-round search cap in seconds (hop-1 uses half of this budget under Lookahead2).
    double roundBudgetSeconds = 4.0;
    double limitSeconds = 1800;
    /// Distinct receiving pins drawn from the persistent queue per batch.
    std::size_t batch1 = 100;
    /// Pins sampled on a lookahead child for the second hop.
    std::size_t batch2 = 16;
    std::size_t width = 3;
    std::size_t cecShortlist = 4;
    /// Optional total limit for individually verified RAR moves. Zero uses the time budget alone.
    std::size_t maxCommits = 0;
    /// Publish a full disk round-trip + original-vs-reloaded ABC checkpoint every N verified moves (always also at baseline and end).
    std::size_t checkpointEveryCommits = 1;
    /// Optional time interval (seconds) forcing a certified checkpoint if uncheckpointed moves exist. Zero disables time trigger.
    double checkpointIntervalSeconds = 0.0;
    /// Refill the pin queue for another full pass when the queue drains if the prior pass committed moves and time remains.
    bool multiPass = false;
    /// Skip writing verbose per-candidate .candidates.tsv and .tiers.tsv logs (keeps .rounds.tsv, .lookahead.tsv, and checkpoints).
    bool compactLogs = false;
    std::uint32_t seed = 1;
    std::size_t maxAlternatives = 4;
    std::size_t maxTrials = 2000;
};

struct OptimizeSummary {
    std::size_t gatesBefore = 0;
    std::size_t gatesAfter = 0;
    /// RAR moves saved in a certified checkpoint.
    std::size_t commits = 0;
    std::size_t rounds = 0;
    /// Number of ABC comparison pairs requested, including checkpoint proofs.
    std::size_t cecCalls = 0;
    std::string status;
};

/// Search and score RAR on native BENCH. Each committed path is stagewise checked by ABC.
[[nodiscard]] OptimizeSummary optimizeCircuit(aig::Circuit circuit, const OptimizeOptions& options,
                                              std::ostream& log, const std::string& outputPath);

int runOptimizeCommand(int argc, char** argv);

}  // namespace satrar::rar
