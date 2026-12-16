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
    enum class Format { Auto, Bench, Aag };

    Format format = Format::Auto;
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
    /// P0.1: Directly remove target pins proved unconditionally redundant (targetConflict == true) without adding a wrapper.
    bool directRedundancy = false;
    /// P0.2: Absorb alternative conditions directly into compatible native multi-input dominator gates (AND/NOR/OR/NAND/NOT/BUF).
    bool absorbDominator = false;
    /// P0.3: Search both dominator sa0 (AND-dual) and dominator sa1 (OR/NAND-dual) polarities.
    bool dualDominatorPolarity = false;
    /// P1.1: Dynamically shrink batch1 on active commit streaks and enlarge on consecutive empty rounds.
    bool adaptiveBatch = false;
    /// P1.2: Break equal-gain ties in favor of zero-wrapper absorption and higher unlocked MFFC.
    bool structuralTieBreak = false;
    /// P2: On late passes or stalls, enable SrarSubCircuit and TwoWayRarL1 probes on high-MFFC pins.
    bool lateDeepSearch = false;
    /// Maximum saved branch checkpoints for backtracking (0 disables backtracking).
    std::size_t backtrackDepth = 0;
    /// Consecutive empty rounds before backtracking to an alternate branch decision.
    std::size_t backtrackStallRounds = 120;
    /// Maximum number of backtracks allowed in a single run.
    std::size_t maxBacktracks = 8;
    /// Early-stop after this many seconds without any strict new global-best gate reduction (0 disables).
    double stallSeconds = 0.0;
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
    /// Publish a full disk round-trip + original-vs-reloaded ABC checkpoint every N moves (always also at baseline and end).
    std::size_t checkpointEveryCommits = 1;
    /// Optional time interval (seconds) forcing a certified checkpoint if uncheckpointed moves exist. Zero disables time trigger.
    double checkpointIntervalSeconds = 0.0;
    /// Skip per-step addition/removal ABC &cec; certify via periodic/final disk-reloaded original-vs-reloaded ABC &cec
    /// checkpoints with automatic rollback to the last certified circuit on hard failure. Pass --step-cec for per-step CEC.
    bool checkpointOnlyCec = true;
    /// Refill the pin queue for another full pass when the queue drains if the prior pass committed moves and time remains.
    bool multiPass = false;
    /// Skip writing verbose per-candidate .candidates.tsv and .tiers.tsv logs (keeps .rounds.tsv, .lookahead.tsv, and checkpoints).
    bool compactLogs = false;
    /// Worker threads for parallel pin-batch evaluation (0 = auto up to 8 cores, 1 = single-threaded).
    std::size_t threads = 1;
    /// Enable combinational 512-bit bit-parallel simulation pre-filter for sound 1-literal wire pruning.
    bool enableSimFilter = true;
    /// Only reserve a zero-gain first-step move for hop-2 lookahead when direct removal, MFFC >= 4, or newlySingleUse >= 3.
    bool filterLowYieldZeroLookahead = false;
    /// Under Lookahead2, skip hop-2 expansion whenever hop-1 already found a positive-gain move (commit greedily).
    bool greedyOnPositive = false;
    /// Bounded 1024-bit sim-filtered 2-literal GateAlternative probes on high-MFFC (releaseHint >= 2) pins (0 disables).
    std::size_t maxPairProbes = 0;
    /// Scale pair probe budget by release cone size (effRelease==2 -> <=4, ==3 -> <=8, >=4 -> maxPairProbes)
    /// and rank existing AIG strash-hit pairs first.
    bool tieredPairProbes = false;
    /// Under Lookahead2, trigger hop-2 only every K consecutive empty rounds (0 = every empty round).
    std::size_t lookaheadStallRounds = 0;
    /// Maximum provably disjoint-cone positive-gain moves committed per revision rebuild in Greedy checkpoint-only AIG mode.
    std::size_t maxBatchCommit = 1;
    /// Optional TSV output path dumping per-AND-node SAT hotspot scores (mffc, fanout, reconvergence, hits) for SAT-guided Window LNS.
    std::string dumpHotspotsPath;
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
