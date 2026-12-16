#include "satrar/rar/Optimizer.hpp"

#include "satrar/aig/AagParser.hpp"
#include "satrar/aig/AagWriter.hpp"
#include "satrar/aig/BenchParser.hpp"
#include "satrar/aig/BenchWriter.hpp"
#include "satrar/analysis/CircuitSim.hpp"
#include "satrar/rar/AigRewrite.hpp"
#include "satrar/rar/EquivalenceChecker.hpp"
#include "satrar/rar/NativeRewrite.hpp"
#include "satrar/rar/SatRarEngine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace satrar::rar {
namespace {

using Clock = std::chrono::steady_clock;
using PinKey = std::uint64_t;

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

Clock::duration seconds(double value) {
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(value));
}

PinKey pinKey(std::uint32_t var, std::uint8_t pin) {
    return (static_cast<PinKey>(var) << 8) | pin;
}

/// Persistent worker pool reusing (numWorkers - 1) OS threads; calling thread serves as worker 0.
class ThreadPool {
public:
    explicit ThreadPool(std::size_t totalThreads)
        : totalThreads_(std::max<std::size_t>(1, totalThreads)) {
        if (totalThreads_ <= 1) return;
        workers_.reserve(totalThreads_ - 1);
        for (std::size_t i = 1; i < totalThreads_; ++i) {
            workers_.emplace_back([this, i] { workerLoop(i); });
        }
    }

    ~ThreadPool() {
        if (workers_.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
            ++generation_;
        }
        cvStart_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    [[nodiscard]] std::size_t size() const noexcept { return totalThreads_; }

    void run(std::size_t activeWorkers, std::function<void(std::size_t)> task) {
        const std::size_t count = std::min(activeWorkers, totalThreads_);
        if (count <= 1) {
            if (count == 1) task(0);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            currentTask_ = &task;
            activeCount_ = count;
            remaining_ = count - 1;
            ++generation_;
        }
        cvStart_.notify_all();
        task(0);
        std::unique_lock<std::mutex> lock(mu_);
        cvDone_.wait(lock, [this] { return remaining_ == 0; });
        currentTask_ = nullptr;
    }

private:
    void workerLoop(std::size_t tid) {
        std::size_t seenGen = 0;
        for (;;) {
            std::function<void(std::size_t)>* taskPtr = nullptr;
            bool runMe = false;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cvStart_.wait(lock, [this, seenGen] { return generation_ != seenGen; });
                seenGen = generation_;
                if (stop_) return;
                if (tid < activeCount_) {
                    taskPtr = currentTask_;
                    runMe = true;
                }
            }
            if (runMe && taskPtr) {
                (*taskPtr)(tid);
                std::lock_guard<std::mutex> lock(mu_);
                if (--remaining_ == 0) {
                    cvDone_.notify_one();
                }
            }
        }
    }

    std::size_t totalThreads_ = 1;
    std::vector<std::thread> workers_;
    std::mutex mu_;
    std::condition_variable cvStart_;
    std::condition_variable cvDone_;
    std::function<void(std::size_t)>* currentTask_ = nullptr;
    std::size_t activeCount_ = 0;
    std::size_t remaining_ = 0;
    std::size_t generation_ = 0;
    bool stop_ = false;
};

struct WorkerSlot {
    analysis::FaultContext context;
    SatRarEngine engine;

    WorkerSlot(std::shared_ptr<const analysis::FaultContextShared> shared, bool cacheDominatorProjections)
        : context(std::move(shared), cacheDominatorProjections), engine(context) {}
};

struct Revision {
    bool aigMode = false;
    bool cacheDominatorProjections = true;
    std::shared_ptr<const analysis::FaultContextShared> shared;
    std::optional<NativeRewriteIndex> nativeIndex;
    std::optional<AigRewriteIndex> aigIndex;
    analysis::CircuitSim sim;
    double simBuildSeconds = 0.0;
    std::vector<std::unique_ptr<WorkerSlot>> workers;
    mutable std::string aigerBytes;

    Revision(aig::Circuit circuit, bool cacheDominatorProjectionsIn, bool useAigMode = false,
             std::string precomputedAiger = {}, bool buildSim = true, std::uint64_t simSeed = 1,
             std::vector<aig::NodeId> precomputedTopo = {},
             const analysis::CexPatternBank* cexBank = nullptr)
        : aigMode(useAigMode), cacheDominatorProjections(cacheDominatorProjectionsIn),
          shared(std::make_shared<analysis::FaultContextShared>(std::move(circuit), std::move(precomputedTopo))),
          aigerBytes(std::move(precomputedAiger)) {
        if (aigMode) {
            aigIndex.emplace(shared->circuit, shared->topo);
        } else {
            nativeIndex.emplace(shared->circuit);
        }
        if (buildSim) {
            const auto s0 = Clock::now();
            sim = analysis::CircuitSim(shared->circuit, shared->topo, simSeed, cexBank);
            simBuildSeconds = elapsed(s0);
        }
        workers.push_back(std::make_unique<WorkerSlot>(shared, cacheDominatorProjections));
    }
    void ensureWorkers(std::size_t count) {
        while (workers.size() < count) {
            workers.push_back(std::make_unique<WorkerSlot>(shared, cacheDominatorProjections));
        }
    }
    [[nodiscard]] const aig::Circuit& circuit() const { return shared->circuit; }
    [[nodiscard]] analysis::FaultContext& primaryContext() { return workers[0]->context; }
    [[nodiscard]] SatRarEngine& primaryEngine() { return workers[0]->engine; }
    [[nodiscard]] int gateCount() const noexcept { return aigMode ? aigIndex->andCount() : nativeIndex->gateCount(); }
    [[nodiscard]] int references(aig::NodeId id) const {
        return aigMode ? aigIndex->references(id) : nativeIndex->references(id);
    }
    [[nodiscard]] bool live(aig::NodeId id) const { return aigMode ? aigIndex->live(id) : nativeIndex->live(id); }
    [[nodiscard]] std::string name(aig::NodeId id) const {
        return aigMode ? aigIndex->name(id) : nativeIndex->name(id);
    }
    [[nodiscard]] const std::string& cachedAiger(double& writeSeconds) const {
        if (aigerBytes.empty()) {
            const auto start = Clock::now();
            aigerBytes = EquivalenceChecker::serializeBinaryAiger(shared->circuit);
            writeSeconds += elapsed(start);
        }
        return aigerBytes;
    }
    void setCachedAiger(std::string bytes) const {
        if (!bytes.empty()) aigerBytes = std::move(bytes);
    }
};

struct Patch {
    std::optional<NativeRewrite> native;
    std::optional<AigRewrite> aig;

    explicit Patch(const Revision& revision) {
        if (revision.aigMode) {
            aig.emplace(*revision.aigIndex);
        } else {
            native.emplace(*revision.nativeIndex);
        }
    }
    void add(const Alternative& alternative, bool absorbIntoDominator) {
        if (aig) aig->add(alternative);
        else native->add(alternative, absorbIntoDominator);
    }
    void remove(analysis::PinFault target) {
        if (aig) aig->remove(target);
        else native->remove(target);
    }
    [[nodiscard]] bool valid() const noexcept { return aig ? aig->valid() : true; }
    [[nodiscard]] bool cycleRejected() const noexcept { return aig ? aig->cycleRejected() : false; }
    [[nodiscard]] int gateCount() const noexcept { return aig ? aig->andCount() : native->gateCount(); }
    [[nodiscard]] std::size_t addedGateCount() const noexcept {
        return aig ? aig->addedAndCount() : native->addedGateCount();
    }
    [[nodiscard]] std::size_t strashHits() const noexcept { return aig ? aig->strashHits() : 0u; }
    [[nodiscard]] std::size_t associativeStrashHits() const noexcept {
        return aig ? aig->associativeStrashHits() : 0u;
    }
    [[nodiscard]] aig::Circuit materialize() const { return aig ? aig->materialize() : native->materialize(); }
    [[nodiscard]] std::pair<aig::Circuit, std::vector<aig::NodeId>> materializeWithTopo() const {
        if (aig) return aig->materializeWithTopo();
        return {native->materialize(), {}};
    }
    [[nodiscard]] std::vector<std::uint32_t> affectedVariables() const {
        return aig ? aig->affectedVariables() : native->affectedVariables();
    }
    [[nodiscard]] std::vector<std::uint32_t> triggerVariables() const {
        return aig ? aig->triggerVariables() : native->triggerVariables();
    }
    [[nodiscard]] std::vector<std::string> removedGates() const {
        return aig ? aig->removedGates() : native->removedGates();
    }
    [[nodiscard]] std::size_t newlySingleUseGates() const {
        return aig ? aig->newlySingleUseGates() : native->newlySingleUseGates();
    }
    [[nodiscard]] int maxUnlockedMffc(int cap = 16) const {
        return aig ? aig->maxUnlockedMffc(cap) : native->maxUnlockedMffc(cap);
    }
};

/// Persistent structural and exploration queues. Priorities are updated only near a rewrite.
class PinQueue {
public:
    PinQueue(const Revision& revision, std::uint32_t seed) {
        std::vector<PinKey> keys;
        const auto& nodes = revision.circuit().nodes();
        for (aig::NodeId id = 0; id < nodes.size(); ++id) {
            if (!nodes[id].isLogic() || !revision.live(id)) continue;
            const auto inputs = nodes[id].inputLiterals();
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const auto key = pinKey(nodes[id].aagVar, static_cast<std::uint8_t>(i));
                offer(revision, key, 1);
                if (assigned_.count(key) != 0) keys.push_back(key);
            }
        }
        std::mt19937 random(seed);
        std::shuffle(keys.begin(), keys.end(), random);
        exploration_.assign(keys.begin(), keys.end());
    }

    [[nodiscard]] std::vector<PinKey> take(std::size_t count) {
        std::vector<PinKey> result;
        const auto rankedCount = std::max<std::size_t>(1, count * 7 / 10);
        for (std::size_t i = 0; i < rankedCount && i < count && !ranked_.empty(); ++i) {
            takePin(ranked_.begin()->key, result);
        }
        while (result.size() < count && !exploration_.empty()) {
            const auto key = exploration_.front();
            exploration_.pop_front();
            if (assigned_.count(key) != 0) takePin(key, result);
        }
        while (result.size() < count && !ranked_.empty()) takePin(ranked_.begin()->key, result);
        return result;
    }

    void refresh(const Revision& previous, const Revision& next, const std::vector<std::uint32_t>& touched) {
        const auto& before = previous.circuit();
        const auto& after = next.circuit();
        std::unordered_set<std::uint32_t> receivers(touched.begin(), touched.end());
        for (const auto var : touched) {
            for (const auto* circuit : {&before, &after}) {
                const auto id = circuit->findNodeByAigVar(var);
                if (id == aig::kInvalidNodeId) continue;
                for (const auto wire : circuit->fanoutWires(id)) {
                    receivers.insert(circuit->nodes()[wire.destination].aagVar);
                }
            }
        }
        std::vector<std::uint32_t> ordered(receivers.begin(), receivers.end());
        std::sort(ordered.begin(), ordered.end());
        for (const auto var : ordered) {
            const auto oldId = before.findNodeByAigVar(var);
            if (oldId != aig::kInvalidNodeId && before.nodes()[oldId].isLogic()) {
                const auto pins = before.nodes()[oldId].inputLiterals().size();
                for (std::size_t pin = 0; pin < pins; ++pin) erase(pinKey(var, static_cast<std::uint8_t>(pin)));
            }
            const auto id = after.findNodeByAigVar(var);
            if (id == aig::kInvalidNodeId || !after.nodes()[id].isLogic() || !next.live(id)) continue;
            const auto pins = after.nodes()[id].inputLiterals().size();
            for (std::size_t pin = 0; pin < pins; ++pin) {
                const auto key = pinKey(var, static_cast<std::uint8_t>(pin));
                offer(next, key, 0);
            }
        }
    }

    void retry(const Revision& revision, PinKey key) {
        offer(revision, key, 1);
        if (assigned_.count(key) != 0) exploration_.push_back(key);
    }

    [[nodiscard]] std::vector<PinKey> sample(std::size_t count) const {
        std::vector<PinKey> result;
        for (const auto key : exploration_) {
            if (result.size() == count) break;
            if (assigned_.count(key) != 0) result.push_back(key);
        }
        for (const auto& pin : ranked_) {
            if (result.size() == count) break;
            result.push_back(pin.key);
        }
        return result;
    }

private:
    struct Priority {
        int dirty;
        int refs;
        PinKey key;

        bool operator<(const Priority& other) const {
            if (dirty != other.dirty) return dirty < other.dirty;
            if (refs != other.refs) return refs < other.refs;
            return key < other.key;
        }
    };

    void offer(const Revision& revision, PinKey key, int dirty) {
        const auto& circuit = revision.circuit();
        const auto receiver = circuit.findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
        if (receiver == aig::kInvalidNodeId || !circuit.nodes()[receiver].isLogic() || !revision.live(receiver)) return;
        const auto inputs = circuit.nodes()[receiver].inputLiterals();
        const auto pin = static_cast<std::uint8_t>(key);
        if (pin >= inputs.size() || inputs[pin].isConstant()) return;
        const auto driver = circuit.findNodeByAigVar(inputs[pin].variable());
        const auto refs = circuit.nodes()[driver].isLogic() ? revision.references(driver) : 100000;
        const Priority priority{dirty, refs, key};
        if (assigned_.emplace(key, priority).second) ranked_.insert(priority);
    }

    void erase(PinKey key) {
        const auto found = assigned_.find(key);
        if (found == assigned_.end()) return;
        ranked_.erase(found->second);
        assigned_.erase(found);
    }

    void takePin(PinKey key, std::vector<PinKey>& result) {
        result.push_back(key);
        erase(key);
    }

    std::set<Priority> ranked_;
    std::unordered_map<PinKey, Priority> assigned_;
    std::deque<PinKey> exploration_;
};

struct Move {
    Alternative alternative;
    int gain;
    std::string key;
    std::size_t newlySingleUse;
    int unlockedMffc;
    std::size_t addedGates;
    std::size_t strashHits;
    std::size_t assocStrashHits;
    bool directRemoval;
    const char* stage;
};

const Attachment& attachment(const Alternative& alternative) {
    return std::visit([](const auto& candidate) -> const Attachment& { return candidate.attachment; }, alternative);
}

const char* alternativeKind(const Alternative& alternative) {
    return std::holds_alternative<WireAlternative>(alternative) ? "wire" : "gate";
}

bool keepAlternative(const Alternative& alternative, OptimizeOptions::Alternatives kind) {
    return kind == OptimizeOptions::Alternatives::Both ||
           (kind == OptimizeOptions::Alternatives::Wire) == std::holds_alternative<WireAlternative>(alternative);
}

SatRarOptions searchOptions(const OptimizeOptions& options, Clock::time_point deadline) {
    SatRarOptions search;
    search.mode = options.alternatives == OptimizeOptions::Alternatives::Wire ? SatRarMode::SrarWire
                                                                              : SatRarMode::SrarGate;
    search.includeDominatorSa1 = options.dualDominatorPolarity;
    search.maxTrials = options.maxTrials;
    search.cancelled = [deadline] { return Clock::now() >= deadline; };
    return search;
}

std::string sources(const Revision& revision, const Alternative& alternative) {
    std::string names;
    const auto append = [&](aig::Literal edge) {
        if (!names.empty()) names += ',';
        if (edge.isConstant()) {
            names += edge.valueIfConstant() ? "1" : "0";
            return;
        }
        if (edge.inverted()) names += '~';
        names += revision.name(revision.circuit().findNodeByAigVar(edge.variable()));
    };
    std::visit([&](const auto& candidate) {
        if constexpr (std::is_same_v<std::decay_t<decltype(candidate)>, WireAlternative>) {
            append(candidate.source);
        } else {
            for (const auto operand : candidate.conjunction) append(operand);
            for (const auto operand : candidate.disjunction) append(operand);
        }
    }, alternative);
    return names;
}

std::string join(const std::vector<std::string>& values) {
    std::string result;
    for (const auto& value : values) {
        if (!result.empty()) result += ',';
        result += value;
    }
    return result;
}

struct Metrics {
    struct Outcome {
        std::size_t attempts = 0;
        std::size_t wins = 0;
        double gain = 0;
        double seconds = 0;
    };
    struct Tier {
        std::array<Outcome, 4> outcomes;
        std::size_t opportunities = 0;
        std::size_t promoted = 0;
        std::size_t improved = 0;
        double querySeconds = 0;
        double deepSeconds = 0;
    };
    std::array<Tier, 2> tiers;
    std::ostream* tierLog = nullptr;
    std::ostream* lookaheadLog = nullptr;
    std::size_t queries = 0;
    std::size_t wire = 0;
    std::size_t gate = 0;
    double search = 0;
    double preview = 0;
    double lookahead = 0;
    double lookaheadRebuild = 0;
    std::size_t lookaheadRebuilds = 0;
    double lookaheadSearch = 0;
    std::size_t lookaheadSkippedEmpty = 0;
    std::size_t lookaheadSkippedLowYield = 0;
    double simBuild = 0;
    std::size_t simFiltered = 0;
    double commitRebuild = 0;
    std::size_t commitRebuilds = 0;
    double materialize = 0;
    double revisionRebuild = 0;
    std::size_t revisionRebuilds = 0;
    double cec = 0;
    double moveCec = 0;
    double checkpointCec = 0;
    double aigerWrite = 0;
    double abcRun = 0;
    double serialize = 0;
    double checkpoint = 0;
    double scheduling = 0;
    double projection = 0;
    std::size_t projectionBuilds = 0;
    std::size_t projectionCacheHits = 0;
    std::size_t singleAffectedNary = 0;
    std::size_t singleAffectedUnary = 0;
    std::size_t multiAffectedGates = 0;
    std::size_t multiAffectedXor = 0;
    std::size_t projectionSkipped = 0;
    double setup = 0;
    double shallow = 0;
    std::size_t shallowTrials = 0;
    std::size_t deepTrials = 0;
    std::size_t deepRoots = 0;
    std::size_t shallowCutoffs = 0;
    std::size_t zeroGainReserved = 0;
    std::size_t zeroGainCommitted = 0;
    std::size_t zeroGainPositivePaths = 0;
    std::size_t negGainExplored = 0;
    std::size_t negGainCommitted = 0;
    std::size_t negGainPositivePaths = 0;
    std::size_t directRedundancyFound = 0;
    std::size_t directRedundancyCommitted = 0;
    std::size_t zeroWrapperCommitted = 0;
    std::size_t sa1Committed = 0;
    std::size_t backtracks = 0;
    std::size_t backtrackWins = 0;
    std::size_t postBacktrackImprovements = 0;
    std::size_t checkpointRollbacks = 0;
    struct NegBucket {
        std::size_t attempts = 0;
        std::size_t wins = 0;
        double netGain = 0;
    };
    std::array<NegBucket, 4> negBuckets;
    std::size_t lookaheadChildren = 0;
    std::size_t lookaheadTruncated = 0;
    std::size_t previewPosGain = 0;
    std::size_t previewZeroGain = 0;
    std::size_t previewNegGain = 0;
    std::size_t previewStrashHits = 0;
    std::size_t previewAssocStrashHits = 0;
    std::size_t previewCycleRejected = 0;
    std::size_t commitStrashHits = 0;
    std::size_t commitAssocStrashHits = 0;
    std::size_t pairProbes = 0;
    std::size_t pairFound = 0;
    std::size_t pairCommitted = 0;
    std::size_t pairStrashHits = 0;
    std::size_t zeroPairKept = 0;
    std::size_t lookaheadStallSkipped = 0;
    std::size_t cexHarvested = 0;
    std::size_t batchRounds = 0;
    std::size_t batchExtraCommits = 0;
};

struct SearchResult {
    std::vector<Move> moves;
    std::size_t consumed = 0;
    std::vector<std::vector<std::pair<std::uint32_t, bool>>> cexSamples;
};

int releaseHint(const Revision& revision, aig::Literal driver) {
    const auto& circuit = revision.circuit();
    std::vector<aig::Literal> pending{driver};
    std::unordered_set<aig::NodeId> seen;
    while (!pending.empty() && seen.size() < 6) {
        const auto edge = pending.back();
        pending.pop_back();
        if (edge.isConstant()) continue;
        const auto id = circuit.findNodeByAigVar(edge.variable());
        if (circuit.nodes()[id].isLogic() && revision.references(id) == 1 && seen.insert(id).second) {
            for (const auto input : circuit.nodes()[id].inputLiterals()) pending.push_back(input);
        }
    }
    return static_cast<int>(seen.size());
}

SearchResult searchPins(Revision& revision, const std::vector<PinKey>& pins, const OptimizeOptions& options,
                        Clock::time_point deadline, std::size_t round, int hop,
                        const std::string& parentKey, Metrics& metrics, std::ostream* candidates,
                        bool allowLateDeep = false, bool fullDualPolarity = false, ThreadPool* pool = nullptr) {
    SearchResult result;
    const bool tiered = options.gateSearch != OptimizeOptions::GateSearch::Full &&
                        options.alternatives != OptimizeOptions::Alternatives::Wire;
    const bool shallowOnly = tiered && options.gateSearch == OptimizeOptions::GateSearch::ShallowOnly;
    const bool rankAlternatives = tiered || options.rankAlternatives;
    const bool scoreZeroGain = hop == 1 && options.policy == OptimizeOptions::Policy::Lookahead2 &&
                               options.reserveZeroGainLookahead;
    const bool scoreNegative = hop == 1 && options.policy == OptimizeOptions::Policy::Lookahead2 &&
                               options.negativeLookaheadFloor < 0;
    const analysis::CircuitSim* simPtr =
        (options.enableSimFilter && !revision.sim.empty()) ? &revision.sim : nullptr;

    // Parallel lock-free work-stealing path for non-tiered batches (all AIG mode & Wire BENCH mode).
    const std::size_t desiredWorkers =
        (pool && pool->size() > 1 && !tiered && pins.size() >= 4)
            ? (hop == 1 ? std::min<std::size_t>(pool->size(), pins.size())
                        : std::min<std::size_t>(std::min<std::size_t>(2, pool->size()),
                                                std::max<std::size_t>(1, pins.size() / 4)))
            : 1u;
    if (desiredWorkers > 1) {
        revision.ensureWorkers(desiredWorkers);
        struct PinOut {
            bool consumed = false;
            std::vector<Move> moves;
            std::string candidateLines;
        };
        struct WorkerMetrics {
            std::size_t queries = 0;
            std::size_t wire = 0;
            std::size_t gate = 0;
            double preview = 0;
            double projection = 0;
            double setup = 0;
            std::size_t projectionBuilds = 0;
            std::size_t projectionCacheHits = 0;
            std::size_t singleAffectedNary = 0;
            std::size_t singleAffectedUnary = 0;
            std::size_t multiAffectedGates = 0;
            std::size_t multiAffectedXor = 0;
            std::size_t projectionSkipped = 0;
            std::size_t simFiltered = 0;
            std::size_t directRedundancyFound = 0;
            std::size_t previewPosGain = 0;
            std::size_t previewZeroGain = 0;
            std::size_t previewNegGain = 0;
            std::size_t previewStrashHits = 0;
            std::size_t previewAssocStrashHits = 0;
            std::size_t previewCycleRejected = 0;
            std::size_t pairProbes = 0;
            std::size_t pairFound = 0;
            std::size_t pairStrashHits = 0;
            std::size_t zeroPairKept = 0;
            std::vector<std::vector<std::pair<std::uint32_t, bool>>> cexSamples;
        };
        std::vector<PinOut> perPin(pins.size());
        std::vector<WorkerMetrics> wm(desiredWorkers);
        std::atomic<std::size_t> nextIdx{0};
        const auto batchWallStart = Clock::now();
        pool->run(desiredWorkers, [&](std::size_t tid) {
            auto& slot = *revision.workers[tid];
            auto& local = wm[tid];
            for (;;) {
                if (Clock::now() >= deadline) break;
                const std::size_t idx = nextIdx.fetch_add(1, std::memory_order_relaxed);
                if (idx >= pins.size()) break;
                auto& out = perPin[idx];
                out.consumed = true;
                const auto key = pins[idx];
                const auto id = revision.circuit().findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
                const auto pin = static_cast<std::uint8_t>(key);
                if (id == aig::kInvalidNodeId || !revision.circuit().nodes()[id].isLogic() || !revision.live(id)) {
                    continue;
                }
                const auto inputs = revision.circuit().nodes()[id].inputLiterals();
                if (pin >= inputs.size() || inputs[pin].isConstant()) continue;
                const auto hint = (allowLateDeep || options.maxPairProbes > 0) ? releaseHint(revision, inputs[pin]) : 0;
                const auto otherHint =
                    (options.maxPairProbes > 0 && inputs.size() == 2 && !inputs[1 - pin].isConstant())
                        ? releaseHint(revision, inputs[1 - pin])
                        : 0;
                std::ostringstream candStream;
                for (const auto stuck : {analysis::StuckAt::Zero, analysis::StuckAt::One}) {
                    if (Clock::now() >= deadline) break;
                    // On a 2-input AND with non-constant inputs, pin 0 sa0 and pin 1 sa0 have identical
                    // activation (a=1, b=1), output effect (1->0), dominators, and removal (gate -> 0).
                    if (stuck == analysis::StuckAt::Zero && pin == 1 && revision.circuit().nodes()[id].isAnd() &&
                        inputs.size() == 2 && !inputs[0].isConstant() && !inputs[1].isConstant()) {
                        continue;
                    }
                    const auto queryDeadline = std::min(deadline, Clock::now() + seconds(0.35));
                    const analysis::PinFault fault{{id, pin}, stuck};
                    struct Preview {
                        bool valid = true;
                        int gain = 0;
                        std::string removed;
                        std::size_t newlySingleUse = 0;
                        int unlockedMffc = 0;
                        std::size_t addedGates = 0;
                        std::size_t strashHits = 0;
                        std::size_t assocStrashHits = 0;
                    };
                    std::unordered_map<std::string, Preview> cachedPreviews;
                    const auto preview = [&](const Alternative& alternative, const std::string& keyText) -> const Preview& {
                        const auto cached = cachedPreviews.find(keyText);
                        if (cached != cachedPreviews.end()) return cached->second;
                        const auto began = Clock::now();
                        Patch patch(revision);
                        patch.add(alternative, options.absorbDominator);
                        patch.remove(fault);
                        if (!patch.valid()) {
                            if (patch.cycleRejected()) ++local.previewCycleRejected;
                            auto inserted = cachedPreviews.emplace(keyText, Preview{false, -1000000, {}, 0, 0, 0, 0, 0});
                            local.preview += elapsed(began);
                            return inserted.first->second;
                        }
                        const auto gain = revision.gateCount() - patch.gateCount();
                        const auto addedGates = patch.addedGateCount();
                        const auto sHits = patch.strashHits();
                        const auto aHits = patch.associativeStrashHits();
                        if (gain > 0) ++local.previewPosGain;
                        else if (gain == 0) ++local.previewZeroGain;
                        else ++local.previewNegGain;
                        if (sHits > 0) ++local.previewStrashHits;
                        if (aHits > 0) ++local.previewAssocStrashHits;
                        const bool wantSingleUse =
                            (scoreZeroGain && gain == 0) ||
                            (scoreNegative && gain < 0 && gain >= options.negativeLookaheadFloor) ||
                            (options.structuralTieBreak && gain >= 0);
                        const auto newlySingleUse = wantSingleUse ? patch.newlySingleUseGates() : 0;
                        const auto unlockedMffc =
                            ((scoreNegative && gain < 0 && gain >= options.negativeLookaheadFloor) ||
                             (options.structuralTieBreak && gain >= 0))
                                ? patch.maxUnlockedMffc()
                                : 0;
                        auto inserted = cachedPreviews.emplace(
                            keyText, Preview{true, gain, join(patch.removedGates()), newlySingleUse, unlockedMffc,
                                             addedGates, sHits, aHits});
                        local.preview += elapsed(began);
                        return inserted.first->second;
                    };
                    auto search = searchOptions(options, queryDeadline);
                    search.sim = simPtr;
                    search.strashMap = revision.aigIndex ? &revision.aigIndex->strashMap() : nullptr;
                    search.collectCex = (simPtr != nullptr && hop == 1 && local.cexSamples.size() < 4);
                    if (options.maxPairProbes > 0 && hop == 1) {
                        const int effRelease = hint + (stuck == analysis::StuckAt::Zero ? otherHint : 0);
                        if (effRelease >= 2) {
                            if (options.tieredPairProbes) {
                                if (effRelease == 2) search.maxPairProbes = std::min<std::size_t>(options.maxPairProbes, 4);
                                else if (effRelease == 3) search.maxPairProbes = std::min<std::size_t>(options.maxPairProbes, 8);
                                else search.maxPairProbes = options.maxPairProbes;
                            } else {
                                search.maxPairProbes = options.maxPairProbes;
                            }
                        }
                    }
                    const bool useFullDual =
                        revision.aigMode ? options.dualDominatorPolarity
                                         : (fullDualPolarity || (options.dualDominatorPolarity && hint >= 3));
                    if (options.dualDominatorPolarity && !useFullDual) {
                        search.preferNativeDominatorPolarity = true;
                    }
                    slot.engine.setPinTarget(fault);
                    slot.engine.setOptions(std::move(search));
                    auto found = slot.engine.run();
                    auto stats = slot.engine.statistics();
                    auto accumulateFaultProfile = [&](const SatRarStatistics& s) {
                        local.projection += s.profileProjection;
                        local.setup += s.profileSetup;
                        local.simFiltered += s.simFiltered;
                        local.pairProbes += s.pairProbes;
                        local.pairFound += s.pairCandidates;
                        local.pairStrashHits += s.pairStrashHits;
                        for (const auto& sample : s.cexSamples) {
                            if (local.cexSamples.size() < 4) {
                                local.cexSamples.push_back(sample);
                            }
                        }
                        const auto& fp = slot.context.profile();
                        local.projectionBuilds += fp.projections;
                        local.projectionCacheHits += fp.projectionCacheHits;
                        local.singleAffectedNary += fp.singleAffectedNary;
                        local.singleAffectedUnary += fp.singleAffectedUnary;
                        local.multiAffectedGates += fp.multiAffectedGates;
                        local.multiAffectedXor += fp.multiAffectedXor;
                        local.projectionSkipped += fp.projectionSkipped;
                    };
                    accumulateFaultProfile(stats);
                    bool lateL1Used = false;
                    if (allowLateDeep && found.empty() && !stats.targetConflict && hint >= 3 &&
                        Clock::now() < queryDeadline) {
                        auto l1 = searchOptions(options, queryDeadline);
                        l1.preferNativeDominatorPolarity = options.dualDominatorPolarity && !useFullDual;
                        l1.mode = SatRarMode::TwoWayRarL1;
                        l1.maxTrials = 200;
                        slot.engine.setOptions(std::move(l1));
                        found = slot.engine.run();
                        const auto l1Stats = slot.engine.statistics();
                        accumulateFaultProfile(l1Stats);
                        stats.targetConflict = stats.targetConflict || l1Stats.targetConflict;
                        lateL1Used = !found.empty();
                    }
                    if (options.directRedundancy && stats.targetConflict) {
                        ++local.directRedundancyFound;
                        found.push_back(WireAlternative{
                            Attachment{fault, id, "RedundantTarget", analysis::StuckAt::Zero}, aig::Literal(1)});
                    }
                    ++local.queries;
                    std::size_t wireKept = 0;
                    std::size_t gateKept = 0;
                    struct Scored {
                        const Alternative* move;
                        std::string key;
                        const Preview* estimate;
                        bool directRemoval;
                        const char* stage;
                    };
                    std::vector<Scored> scored;
                    for (std::size_t i = 0; i < found.size(); ++i) {
                        const auto& alternative = found[i];
                        const bool directRemoval =
                            std::holds_alternative<WireAlternative>(alternative) &&
                            attachment(alternative).evidence == "RedundantTarget";
                        const bool pairProbe =
                            std::holds_alternative<GateAlternative>(alternative) &&
                            attachment(alternative).evidence == "Pair-Probe";
                        if (!directRemoval && !pairProbe && !keepAlternative(alternative, options.alternatives)) continue;
                        const bool wire = std::holds_alternative<WireAlternative>(alternative);
                        auto& kept = wire ? wireKept : gateKept;
                        if (!rankAlternatives && kept >= options.maxAlternatives) continue;
                        if (Clock::now() >= deadline) break;
                        auto keyText = canonicalKey(revision.circuit(), alternative);
                        const auto& estimate = preview(alternative, keyText);
                        if (!estimate.valid) continue;
                        const bool keepZeroPair =
                            pairProbe && options.policy == OptimizeOptions::Policy::Lookahead2 && hop == 1 &&
                            estimate.gain == 0 && (estimate.unlockedMffc >= 4 || estimate.newlySingleUse >= 3);
                        if (pairProbe && estimate.gain <= 0 && !keepZeroPair) continue;
                        if (keepZeroPair) ++local.zeroPairKept;
                        const auto* stage = directRemoval ? "direct" : pairProbe ? "pair" : lateL1Used ? "l1" : "full";
                        scored.push_back({&alternative, std::move(keyText), &estimate, directRemoval, stage});
                        ++kept;
                    }
                    if (rankAlternatives) {
                        std::sort(scored.begin(), scored.end(), [&](const Scored& a, const Scored& b) {
                            if (a.estimate->gain != b.estimate->gain) return a.estimate->gain > b.estimate->gain;
                            if (options.structuralTieBreak) {
                                if (a.directRemoval != b.directRemoval) return a.directRemoval;
                                if (a.estimate->addedGates != b.estimate->addedGates) {
                                    return a.estimate->addedGates < b.estimate->addedGates;
                                }
                                if (a.estimate->unlockedMffc != b.estimate->unlockedMffc) {
                                    return a.estimate->unlockedMffc > b.estimate->unlockedMffc;
                                }
                                if (a.estimate->newlySingleUse != b.estimate->newlySingleUse) {
                                    return a.estimate->newlySingleUse > b.estimate->newlySingleUse;
                                }
                            }
                            return a.key < b.key;
                        });
                    }
                    wireKept = 0;
                    gateKept = 0;
                    for (const auto& score : scored) {
                        const auto& alternative = *score.move;
                        const bool wire = std::holds_alternative<WireAlternative>(alternative);
                        auto& kept = wire ? wireKept : gateKept;
                        if (kept >= options.maxAlternatives) continue;
                        const auto gain = score.estimate->gain;
                        if (candidates) {
                            candStream << round << '\t' << hop << '\t' << parentKey << '\t' << revision.name(id) << '\t'
                                       << int(pin) << "\tsa" << int(stuck) << '\t' << alternativeKind(alternative)
                                       << '\t' << revision.name(attachment(alternative).dominator) << '\t'
                                       << sources(revision, alternative) << '\t' << gain << '\t'
                                       << score.estimate->removed << "\tPreviewed\t" << score.key << '\t'
                                       << score.stage << '\n';
                        }
                        out.moves.push_back({alternative, gain, score.key, score.estimate->newlySingleUse,
                                             score.estimate->unlockedMffc, score.estimate->addedGates,
                                             score.estimate->strashHits, score.estimate->assocStrashHits,
                                             score.directRemoval, score.stage});
                        ++kept;
                        ++(wire ? local.wire : local.gate);
                    }
                }
                if (candidates) {
                    out.candidateLines = candStream.str();
                }
            }
        });
        const double batchWallS = elapsed(batchWallStart);
        double workerPreviewSum = 0.0;
        for (const auto& m : wm) {
            metrics.queries += m.queries;
            metrics.wire += m.wire;
            metrics.gate += m.gate;
            workerPreviewSum += m.preview;
            metrics.projection += m.projection / static_cast<double>(desiredWorkers);
            metrics.setup += m.setup / static_cast<double>(desiredWorkers);
            metrics.projectionBuilds += m.projectionBuilds;
            metrics.projectionCacheHits += m.projectionCacheHits;
            metrics.singleAffectedNary += m.singleAffectedNary;
            metrics.singleAffectedUnary += m.singleAffectedUnary;
            metrics.multiAffectedGates += m.multiAffectedGates;
            metrics.multiAffectedXor += m.multiAffectedXor;
            metrics.projectionSkipped += m.projectionSkipped;
            metrics.simFiltered += m.simFiltered;
            metrics.directRedundancyFound += m.directRedundancyFound;
            metrics.previewPosGain += m.previewPosGain;
            metrics.previewZeroGain += m.previewZeroGain;
            metrics.previewNegGain += m.previewNegGain;
            metrics.previewStrashHits += m.previewStrashHits;
            metrics.previewAssocStrashHits += m.previewAssocStrashHits;
            metrics.previewCycleRejected += m.previewCycleRejected;
            metrics.pairProbes += m.pairProbes;
            metrics.pairFound += m.pairFound;
            metrics.pairStrashHits += m.pairStrashHits;
            metrics.zeroPairKept += m.zeroPairKept;
            for (const auto& sample : m.cexSamples) {
                if (result.cexSamples.size() < 16) {
                    result.cexSamples.push_back(sample);
                }
            }
        }
        const double wallPreview = workerPreviewSum / static_cast<double>(desiredWorkers);
        metrics.preview += wallPreview;
        metrics.search += std::max(0.0, batchWallS - wallPreview);
        for (auto& out : perPin) {
            if (!out.consumed) continue;
            ++result.consumed;
            if (candidates && !out.candidateLines.empty()) *candidates << out.candidateLines;
            for (auto& mv : out.moves) result.moves.push_back(std::move(mv));
        }
        std::sort(result.moves.begin(), result.moves.end(), [&](const Move& first, const Move& second) {
            if (first.gain != second.gain) return first.gain > second.gain;
            if (options.structuralTieBreak) {
                if (first.directRemoval != second.directRemoval) return first.directRemoval;
                if (first.addedGates != second.addedGates) return first.addedGates < second.addedGates;
                if (first.unlockedMffc != second.unlockedMffc) return first.unlockedMffc > second.unlockedMffc;
                if (first.newlySingleUse != second.newlySingleUse) return first.newlySingleUse > second.newlySingleUse;
            }
            return first.key < second.key;
        });
        return result;
    }

    auto& primaryContext = revision.primaryContext();
    auto& primaryEngine = revision.primaryEngine();
    auto& tier = metrics.tiers.at(static_cast<std::size_t>(hop - 1));
    int bestInBatch = 0;
    for (const auto key : pins) {
        if (Clock::now() >= deadline) break;
        ++result.consumed;
        const auto id = revision.circuit().findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
        const auto pin = static_cast<std::uint8_t>(key);
        if (id == aig::kInvalidNodeId || !revision.circuit().nodes()[id].isLogic() || !revision.live(id)) continue;
        const auto inputs = revision.circuit().nodes()[id].inputLiterals();
        if (pin >= inputs.size() || inputs[pin].isConstant()) continue;
        const auto hint = (tiered || allowLateDeep || options.maxPairProbes > 0) ? releaseHint(revision, inputs[pin]) : 0;
        const auto otherHint =
            (options.maxPairProbes > 0 && inputs.size() == 2 && !inputs[1 - pin].isConstant())
                ? releaseHint(revision, inputs[1 - pin])
                : 0;
        for (const auto stuck : {analysis::StuckAt::Zero, analysis::StuckAt::One}) {
            if (Clock::now() >= deadline) break;
            // On a 2-input AND with non-constant inputs, pin 0 sa0 and pin 1 sa0 are identical.
            if (stuck == analysis::StuckAt::Zero && pin == 1 && revision.circuit().nodes()[id].isAnd() &&
                inputs.size() == 2 && !inputs[0].isConstant() && !inputs[1].isConstant()) {
                continue;
            }
            const auto queryDeadline = std::min(deadline, Clock::now() + seconds(0.35));
            const analysis::PinFault fault{{id, pin}, stuck};
            struct Preview {
                bool valid = true;
                int gain = 0;
                std::string removed;
                std::size_t newlySingleUse = 0;
                int unlockedMffc = 0;
                std::size_t addedGates = 0;
                std::size_t strashHits = 0;
                std::size_t assocStrashHits = 0;
            };
            std::unordered_map<std::string, Preview> cachedPreviews;
            const auto preview = [&](const Alternative& alternative, const std::string& keyText) -> const Preview& {
                const auto cached = cachedPreviews.find(keyText);
                if (cached != cachedPreviews.end()) return cached->second;
                const auto began = Clock::now();
                Patch patch(revision);
                patch.add(alternative, options.absorbDominator);
                patch.remove(fault);
                if (!patch.valid()) {
                    if (patch.cycleRejected()) ++metrics.previewCycleRejected;
                    auto inserted = cachedPreviews.emplace(keyText, Preview{false, -1000000, {}, 0, 0, 0, 0, 0});
                    metrics.preview += elapsed(began);
                    return inserted.first->second;
                }
                const auto gain = revision.gateCount() - patch.gateCount();
                const auto addedGates = patch.addedGateCount();
                const auto sHits = patch.strashHits();
                const auto aHits = patch.associativeStrashHits();
                if (gain > 0) ++metrics.previewPosGain;
                else if (gain == 0) ++metrics.previewZeroGain;
                else ++metrics.previewNegGain;
                if (sHits > 0) ++metrics.previewStrashHits;
                if (aHits > 0) ++metrics.previewAssocStrashHits;
                const bool wantSingleUse =
                    (scoreZeroGain && gain == 0) ||
                    (scoreNegative && gain < 0 && gain >= options.negativeLookaheadFloor) ||
                    (options.structuralTieBreak && gain >= 0);
                const auto newlySingleUse = wantSingleUse ? patch.newlySingleUseGates() : 0;
                const auto unlockedMffc =
                    ((scoreNegative && gain < 0 && gain >= options.negativeLookaheadFloor) ||
                     (options.structuralTieBreak && gain >= 0))
                        ? patch.maxUnlockedMffc()
                        : 0;
                auto inserted = cachedPreviews.emplace(
                    keyText, Preview{true, gain, join(patch.removedGates()), newlySingleUse, unlockedMffc, addedGates,
                                     sHits, aHits});
                metrics.preview += elapsed(began);
                return inserted.first->second;
            };
            auto search = searchOptions(options, queryDeadline);
            search.sim = simPtr;
            search.strashMap = revision.aigIndex ? &revision.aigIndex->strashMap() : nullptr;
            if (options.maxPairProbes > 0 && hop == 1) {
                const int effRelease = hint + (stuck == analysis::StuckAt::Zero ? otherHint : 0);
                if (effRelease >= 2) {
                    if (options.tieredPairProbes) {
                        if (effRelease == 2) search.maxPairProbes = std::min<std::size_t>(options.maxPairProbes, 4);
                        else if (effRelease == 3) search.maxPairProbes = std::min<std::size_t>(options.maxPairProbes, 8);
                        else search.maxPairProbes = options.maxPairProbes;
                    } else {
                        search.maxPairProbes = options.maxPairProbes;
                    }
                }
            }
            const bool useFullDual =
                revision.aigMode ? options.dualDominatorPolarity
                                 : (fullDualPolarity || (options.dualDominatorPolarity && hint >= 3));
            if (options.dualDominatorPolarity && !useFullDual) {
                search.preferNativeDominatorPolarity = true;
            }
            const auto start = Clock::now();
            const auto priorPreview = metrics.preview;
            const auto opportunitiesBefore = tier.opportunities;
            primaryEngine.setPinTarget(fault);
            auto found = [&]() -> std::vector<Alternative> {
                if (tiered) search.tieredGateSearch.emplace();
                if (!tiered || shallowOnly) {
                    primaryEngine.setOptions(std::move(search));
                    return primaryEngine.run();
                }
                const auto outcome = [&](const GateSearchOpportunity& item) -> Metrics::Outcome& {
                    return tier.outcomes[std::size_t(item.signaledRoots != 0) * 2 + std::size_t(hint >= 2)];
                };
                const auto rateFor = [&](const GateSearchOpportunity& item) {
                    const auto& bucket = outcome(item);
                    const double probability = (static_cast<double>(bucket.wins) + 0.5) /
                                               (static_cast<double>(bucket.attempts) + 2.0);
                    const double meanGain = (bucket.gain + 1.0) / (static_cast<double>(bucket.wins) + 1.0);
                    const double meanSeconds = (bucket.seconds + 0.008) /
                                               (static_cast<double>(bucket.attempts) + 1.0);
                    return probability * meanGain / std::max(0.001, meanSeconds);
                };
                const auto writeTier = [&](const GateSearchOpportunity& item, double rate, std::size_t roots,
                                           int marginalGain, double cost, const char* result) {
                    if (!metrics.tierLog) return;
                    *metrics.tierLog << round << '\t' << hop << '\t' << parentKey << '\t'
                                     << revision.name(id) << '\t' << int(pin) << "\tsa" << int(stuck) << '\t'
                                     << revision.name(item.attachment) << '\t' << hint << '\t' << item.roots
                                     << '\t' << item.signaledRoots << '\t' << item.shallowGain << '\t'
                                     << bestInBatch << '\t' << rate << '\t' << roots << '\t' << marginalGain << '\t'
                                     << cost << '\t' << result << '\n';
                };
                std::size_t requestedRoots = 0;
                double decisionRate = 0;
                auto& stages = *search.tieredGateSearch;
                stages.gain = [&](const Alternative& alternative) {
                    if (!keepAlternative(alternative, options.alternatives)) return 0;
                    const auto& p = preview(alternative, canonicalKey(revision.circuit(), alternative));
                    return p.valid ? p.gain : 0;
                };
                stages.promote = [&](const GateSearchOpportunity& item) {
                    ++tier.opportunities;
                    decisionRate = rateFor(item);
                    const bool explore = outcome(item).attempts < 2 ||
                                         (tier.opportunities + options.seed) % 10 == 0;
                    const double availableShare = 0.25 * (tier.querySeconds + elapsed(start)) + 0.004;
                    const bool behind = item.shallowGain + std::max(1, hint) < bestInBatch;
                    const bool budget = tier.deepSeconds < availableShare;
                    const bool promising = decisionRate >= (behind ? 24.0 : 12.0);
                    if (!budget || (!explore && !promising)) {
                        writeTier(item, decisionRate, 0, 0, 0, budget ? "SkipRate" : "SkipBudget");
                        return std::size_t{0};
                    }
                    requestedRoots = std::min(item.roots, decisionRate >= 30.0 && item.signaledRoots != 0
                                                             ? std::size_t{2} : std::size_t{1});
                    return requestedRoots;
                };
                stages.observe = [&](const GateSearchOpportunity& item, int gain, double cost, bool cutoff) {
                    const int marginal = std::max(0, item.shallowGain + gain - std::max(item.shallowGain, bestInBatch));
                    auto& bucket = outcome(item);
                    ++bucket.attempts;
                    bucket.wins += marginal > 0;
                    bucket.gain += marginal;
                    bucket.seconds += cost;
                    ++tier.promoted;
                    tier.improved += marginal > 0;
                    tier.deepSeconds += cost;
                    writeTier(item, decisionRate, requestedRoots, marginal, cost, cutoff ? "Capped" : "Probed");
                };
                // These callbacks borrow query-local state, so the engine consumes them synchronously.
                primaryEngine.setOptions(std::move(search));
                auto alternatives = primaryEngine.run();
                primaryEngine.setOptions({});
                return alternatives;
            }();
            auto stats = primaryEngine.statistics();
            auto accumulateFaultProfile = [&](const SatRarStatistics& s) {
                metrics.projection += s.profileProjection;
                metrics.setup += s.profileSetup;
                metrics.simFiltered += s.simFiltered;
                metrics.pairProbes += s.pairProbes;
                metrics.pairFound += s.pairCandidates;
                const auto& fp = primaryContext.profile();
                metrics.projectionBuilds += fp.projections;
                metrics.projectionCacheHits += fp.projectionCacheHits;
                metrics.singleAffectedNary += fp.singleAffectedNary;
                metrics.singleAffectedUnary += fp.singleAffectedUnary;
                metrics.multiAffectedGates += fp.multiAffectedGates;
                metrics.multiAffectedXor += fp.multiAffectedXor;
                metrics.projectionSkipped += fp.projectionSkipped;
            };
            accumulateFaultProfile(stats);
            bool lateSubUsed = false;
            bool lateL1Used = false;
            if (allowLateDeep && found.empty() && !stats.targetConflict && hint >= 2 &&
                options.alternatives != OptimizeOptions::Alternatives::Wire && Clock::now() < queryDeadline) {
                auto sub = searchOptions(options, queryDeadline);
                sub.preferNativeDominatorPolarity = options.dualDominatorPolarity && !useFullDual;
                sub.mode = SatRarMode::SrarSubCircuit;
                sub.maxTrials = std::min<std::size_t>(options.maxTrials, 400);
                primaryEngine.setOptions(std::move(sub));
                found = primaryEngine.run();
                const auto subStats = primaryEngine.statistics();
                accumulateFaultProfile(subStats);
                stats.targetConflict = stats.targetConflict || subStats.targetConflict;
                lateSubUsed = !found.empty();
            }
            if (allowLateDeep && found.empty() && !stats.targetConflict && hint >= 3 && Clock::now() < queryDeadline) {
                auto l1 = searchOptions(options, queryDeadline);
                l1.preferNativeDominatorPolarity = options.dualDominatorPolarity && !useFullDual;
                l1.mode = SatRarMode::TwoWayRarL1;
                l1.maxTrials = 200;
                primaryEngine.setOptions(std::move(l1));
                found = primaryEngine.run();
                const auto l1Stats = primaryEngine.statistics();
                accumulateFaultProfile(l1Stats);
                stats.targetConflict = stats.targetConflict || l1Stats.targetConflict;
                lateL1Used = !found.empty();
            }
            if (options.directRedundancy && stats.targetConflict) {
                ++metrics.directRedundancyFound;
                found.push_back(
                    WireAlternative{Attachment{fault, id, "RedundantTarget", analysis::StuckAt::Zero}, aig::Literal(1)});
            }
            const auto duration = elapsed(start);
            metrics.search += std::max(0.0, duration - (metrics.preview - priorPreview));
            if (tiered) tier.querySeconds += duration;
            metrics.shallow += stats.profileShallow;
            metrics.shallowTrials += stats.shallowTrials;
            metrics.deepTrials += stats.deepTrials;
            metrics.deepRoots += stats.promotedRoots;
            metrics.shallowCutoffs += stats.shallowCutoffs;
            ++metrics.queries;
            const auto row = [&] {
                *candidates << round << '\t' << hop << '\t' << parentKey << '\t' << revision.name(id) << '\t'
                            << int(pin) << "\tsa" << int(stuck) << '\t';
            };
            std::size_t wireKept = 0;
            std::size_t gateKept = 0;
            struct Scored {
                const Alternative* move;
                std::string key;
                const Preview* estimate;
                bool directRemoval;
                const char* stage;
            };
            std::vector<Scored> scored;
            for (std::size_t i = 0; i < found.size(); ++i) {
                const auto& alternative = found[i];
                const bool directRemoval =
                    std::holds_alternative<WireAlternative>(alternative) &&
                    attachment(alternative).evidence == "RedundantTarget";
                const bool pairProbe =
                    std::holds_alternative<GateAlternative>(alternative) &&
                    attachment(alternative).evidence == "Pair-Probe";
                if (!directRemoval && !pairProbe && !keepAlternative(alternative, options.alternatives)) continue;
                const bool wire = std::holds_alternative<WireAlternative>(alternative);
                auto& kept = wire ? wireKept : gateKept;
                if (!rankAlternatives && kept >= options.maxAlternatives) continue;
                if (Clock::now() >= deadline) break;
                auto keyText = canonicalKey(revision.circuit(), alternative);
                const auto& estimate = preview(alternative, keyText);
                if (!estimate.valid) continue;
                const bool keepZeroPair =
                    pairProbe && options.policy == OptimizeOptions::Policy::Lookahead2 && hop == 1 &&
                    estimate.gain == 0 && (estimate.unlockedMffc >= 4 || estimate.newlySingleUse >= 3);
                if (pairProbe && estimate.gain <= 0 && !keepZeroPair) continue;
                if (keepZeroPair) ++metrics.zeroPairKept;
                const bool deep = !lateL1Used && !lateSubUsed &&
                                  std::binary_search(stats.deepAlternativeIndices.begin(), stats.deepAlternativeIndices.end(), i);
                const auto* stage = directRemoval ? "direct" : pairProbe ? "pair" : lateL1Used ? "l1" : lateSubUsed ? "sub" : deep ? "deep" : tiered ? "shallow" : "full";
                scored.push_back({&alternative, std::move(keyText), &estimate, directRemoval, stage});
                ++kept;
            }
            if (rankAlternatives) {
                std::sort(scored.begin(), scored.end(), [&](const Scored& a, const Scored& b) {
                    if (a.estimate->gain != b.estimate->gain) return a.estimate->gain > b.estimate->gain;
                    if (options.structuralTieBreak) {
                        if (a.directRemoval != b.directRemoval) return a.directRemoval;
                        if (a.estimate->addedGates != b.estimate->addedGates) {
                            return a.estimate->addedGates < b.estimate->addedGates;
                        }
                        if (a.estimate->unlockedMffc != b.estimate->unlockedMffc) {
                            return a.estimate->unlockedMffc > b.estimate->unlockedMffc;
                        }
                        if (a.estimate->newlySingleUse != b.estimate->newlySingleUse) {
                            return a.estimate->newlySingleUse > b.estimate->newlySingleUse;
                        }
                    }
                    return a.key < b.key;
                });
            }
            wireKept = 0;
            gateKept = 0;
            for (const auto& score : scored) {
                const auto& alternative = *score.move;
                const bool wire = std::holds_alternative<WireAlternative>(alternative);
                auto& kept = wire ? wireKept : gateKept;
                if (kept >= options.maxAlternatives) continue;
                const auto gain = score.estimate->gain;
                if (candidates) {
                    row();
                    *candidates << alternativeKind(alternative) << '\t'
                                << revision.name(attachment(alternative).dominator) << '\t'
                                << sources(revision, alternative) << '\t' << gain << '\t'
                                << score.estimate->removed << "\tPreviewed\t" << score.key << '\t' << score.stage << '\n';
                }
                result.moves.push_back({alternative, gain, score.key, score.estimate->newlySingleUse,
                                        score.estimate->unlockedMffc, score.estimate->addedGates,
                                        score.estimate->strashHits, score.estimate->assocStrashHits,
                                        score.directRemoval, score.stage});
                bestInBatch = std::max(bestInBatch, gain);
                ++kept;
                ++(wire ? metrics.wire : metrics.gate);
            }
            if (wireKept + gateKept == 0 && candidates) {
                row();
                *candidates << "\t\t\t\t\t"
                            << (stats.targetConflict ? "RedundantTarget" :
                                stats.limitReached || Clock::now() >= deadline ? "SkippedBudget" :
                                 shallowOnly || tier.opportunities > opportunitiesBefore || stats.shallowCutoffs != 0 ? "TieredPartial" :
                                "NoAlternativeFound")
                            << "\t\t\n";
            }
        }
    }
    std::sort(result.moves.begin(), result.moves.end(), [&](const Move& first, const Move& second) {
        if (first.gain != second.gain) return first.gain > second.gain;
        if (options.structuralTieBreak) {
            if (first.directRemoval != second.directRemoval) return first.directRemoval;
            if (first.addedGates != second.addedGates) return first.addedGates < second.addedGates;
            if (first.unlockedMffc != second.unlockedMffc) return first.unlockedMffc > second.unlockedMffc;
            if (first.newlySingleUse != second.newlySingleUse) return first.newlySingleUse > second.newlySingleUse;
        }
        return first.key < second.key;
    });
    return result;
}

struct Path {
    const Move* first;
    std::optional<Move> second;
    int gain;
};

std::vector<PinKey> childPins(const Revision& child, const std::vector<std::uint32_t>& triggers,
                              const std::vector<std::uint32_t>& touched, const std::vector<PinKey>& first,
                              const PinQueue& queue, std::size_t limit, bool causalOnly) {
    std::vector<PinKey> pins;
    std::unordered_set<PinKey> seen;
    const auto add = [&](PinKey key) {
        if (pins.size() >= limit || !seen.insert(key).second) return;
        const auto id = child.circuit().findNodeByAigVar(static_cast<std::uint32_t>(key >> 8));
        if (id == aig::kInvalidNodeId || !child.circuit().nodes()[id].isLogic() || !child.live(id)) return;
        const auto inputs = child.circuit().nodes()[id].inputLiterals();
        const auto pin = static_cast<std::uint8_t>(key);
        if (pin < inputs.size() && !inputs[pin].isConstant()) pins.push_back(key);
    };
    const auto addVars = [&](const std::vector<std::uint32_t>& vars, std::size_t cap) {
        for (const auto var : vars) {
            if (pins.size() >= cap) break;
            const auto id = child.circuit().findNodeByAigVar(var);
            if (id == aig::kInvalidNodeId || !child.circuit().nodes()[id].isLogic() || !child.live(id)) continue;
            const auto inputs = child.circuit().nodes()[id].inputLiterals();
            for (std::size_t pin = 0; pin < inputs.size() && pins.size() < cap; ++pin) {
                add(pinKey(var, static_cast<std::uint8_t>(pin)));
            }
        }
    };
    if (causalOnly) {
        addVars(triggers, limit);
        addVars(touched, limit);
        return pins;
    }
    const auto localLimit = std::max<std::size_t>(1, limit * 3 / 4);
    addVars(touched, localLimit);
    for (const auto key : queue.sample(limit * 2)) add(key);
    for (const auto key : first) add(key);
    return pins;
}

Patch rewrite(const Revision& parent, const Move& move, bool absorbIntoDominator) {
    Patch patch(parent);
    patch.add(move.alternative, absorbIntoDominator);
    patch.remove(attachment(move.alternative).target);
    return patch;
}

struct ChosenPaths {
    std::vector<Path> paths;
    const Move* cachedMove = nullptr;
    std::unique_ptr<Revision> cachedChild;
    std::vector<std::uint32_t> cachedTouched;
    std::vector<std::string> cachedRemoved;
};

ChosenPaths choosePaths(const std::vector<Move>& moves, const std::vector<PinKey>& firstPins,
                        const Revision& parent, const PinQueue& queue, const OptimizeOptions& options,
                        Clock::time_point deadline, std::size_t round, Metrics& metrics,
                        std::ostream* candidates, bool fullDualPolarity = false, ThreadPool* pool = nullptr,
                        bool allowLookahead = true, const analysis::CexPatternBank* cexBank = nullptr) {
    ChosenPaths chosen;
    auto& paths = chosen.paths;
    for (const auto& move : moves) {
        if (move.gain > 0) paths.push_back({&move, std::nullopt, move.gain});
    }
    const bool skipLookaheadForPositive = options.greedyOnPositive && !paths.empty();
    if (options.policy == OptimizeOptions::Policy::Lookahead2 && !skipLookaheadForPositive && !allowLookahead) {
        ++metrics.lookaheadStallSkipped;
    }
    if (options.policy == OptimizeOptions::Policy::Lookahead2 && !skipLookaheadForPositive && allowLookahead) {
        const auto lookaheadStart = Clock::now();
        int cachedBestGain = -1000000;
        const auto negBucketIndex = [](const Move& move) -> std::size_t {
            const bool isWire = std::holds_alternative<WireAlternative>(move.alternative);
            const bool highMffc = move.unlockedMffc + move.gain >= 1;
            return (isWire ? 2u : 0u) + (highMffc ? 1u : 0u);
        };
        const auto negMoveScore = [&](const Move& move) -> double {
            const auto& bucket = metrics.negBuckets[negBucketIndex(move)];
            const double prob = (static_cast<double>(bucket.wins) + 0.5) / (static_cast<double>(bucket.attempts) + 2.0);
            const double meanGain = (bucket.netGain + 1.0) / (static_cast<double>(bucket.wins) + 1.0);
            const double potential =
                1.0 + 0.5 * static_cast<double>(std::max(0, move.unlockedMffc + move.gain)) +
                0.25 * static_cast<double>(std::min<std::size_t>(move.newlySingleUse, 4));
            return prob * meanGain * potential + 0.1 * static_cast<double>(move.gain);
        };
        const auto expand = [&](const Move& move, Clock::time_point childDeadline, const char* childKind,
                                std::size_t slotIndex, bool causalOnly) -> int {
            const auto childStart = Clock::now();
            const double budgetS = std::max(0.0, std::chrono::duration<double>(childDeadline - childStart).count());
            auto patch = rewrite(parent, move, options.absorbDominator);
            if (!patch.valid()) {
                return 0;
            }
            const auto triggers = causalOnly ? patch.triggerVariables() : std::vector<std::uint32_t>{};
            const auto affected = patch.affectedVariables();
            if (causalOnly && triggers.empty() && affected.empty()) {
                ++metrics.lookaheadSkippedEmpty;
                return 0;
            }
            const auto matStart = Clock::now();
            auto [childCircuit, childTopo] = patch.materializeWithTopo();
            metrics.materialize += elapsed(matStart);
            const auto rebuildStart = Clock::now();
            auto child = std::make_unique<Revision>(
                std::move(childCircuit), options.cacheDominatorProjections, parent.aigMode, std::string{},
                options.enableSimFilter, static_cast<std::uint64_t>(options.seed) * 1315423911ULL + round + slotIndex,
                std::move(childTopo), cexBank);
            const double rebuildS = elapsed(rebuildStart);
            metrics.revisionRebuild += rebuildS;
            ++metrics.revisionRebuilds;
            metrics.lookaheadRebuild += rebuildS;
            ++metrics.lookaheadRebuilds;
            metrics.simBuild += child->simBuildSeconds;
            const auto pins =
                childPins(*child, triggers, affected, firstPins, queue, options.batch2, causalOnly);
            const auto search2Start = Clock::now();
            auto result = searchPins(*child, pins, options, childDeadline, round, 2, move.key, metrics, candidates,
                                     false, fullDualPolarity, pool);
            metrics.lookaheadSearch += elapsed(search2Start);
            std::size_t kept = 0;
            int bestSecondGain = 0;
            int bestPathGain = 0;
            for (auto& second : result.moves) {
                if (second.gain <= 0 || move.gain + second.gain <= 0) break;
                const auto gain = move.gain + second.gain;
                if (kept == 0) {
                    bestSecondGain = second.gain;
                    bestPathGain = gain;
                }
                paths.push_back({&move, std::move(second), gain});
                if (++kept >= options.cecShortlist) break;
            }
            const double actualS = elapsed(childStart);
            const bool truncated = result.consumed < pins.size() || Clock::now() >= childDeadline;
            ++metrics.lookaheadChildren;
            if (truncated) ++metrics.lookaheadTruncated;
            if (move.gain == 0 && kept > 0) ++metrics.zeroGainPositivePaths;
            if (move.gain < 0 && kept > 0) ++metrics.negGainPositivePaths;
            if (metrics.lookaheadLog) {
                *metrics.lookaheadLog << round << '\t' << slotIndex << '\t' << childKind << '\t' << move.gain << '\t'
                                      << budgetS << '\t' << actualS << '\t' << rebuildS << '\t' << result.consumed
                                      << '\t' << pins.size() << '\t' << (truncated ? 1 : 0) << '\t' << bestSecondGain
                                      << '\t' << bestPathGain << '\t' << move.key << '\n';
            }
            const int effectiveGain = std::max(move.gain, bestPathGain);
            if (effectiveGain > 0 && (!chosen.cachedChild || effectiveGain > cachedBestGain)) {
                cachedBestGain = effectiveGain;
                chosen.cachedMove = &move;
                chosen.cachedChild = std::move(child);
                chosen.cachedTouched = affected;
                chosen.cachedRemoved = patch.removedGates();
            }
            return bestPathGain;
        };

        const Move* reserved = nullptr;
        std::size_t eligible = 0;
        std::size_t positiveCount = 0;
        std::size_t zeroSeen = 0;
        int bestPositiveGain = 0;
        for (const auto& move : moves) {
            if (move.gain < 0) break;
            ++eligible;
            if (move.gain > 0) {
                ++positiveCount;
                bestPositiveGain = std::max(bestPositiveGain, move.gain);
            }
            if (move.gain == 0) {
                ++zeroSeen;
                if (options.filterLowYieldZeroLookahead && !move.directRemoval &&
                    move.unlockedMffc < 4 && move.newlySingleUse < 3) {
                    continue;
                }
                if (!reserved ||
                    (move.directRemoval != reserved->directRemoval
                         ? move.directRemoval
                         : (move.unlockedMffc != reserved->unlockedMffc
                                ? move.unlockedMffc > reserved->unlockedMffc
                                : move.newlySingleUse > reserved->newlySingleUse))) {
                    reserved = &move;
                }
            }
        }
        if (options.filterLowYieldZeroLookahead && zeroSeen > 0 && !reserved) {
            ++metrics.lookaheadSkippedLowYield;
        }
        const bool allowReserve =
            options.reserveZeroGainLookahead &&
            (!options.filterLowYieldZeroLookahead || positiveCount == 0) &&
            (!options.adaptiveZeroGainLookahead || bestPositiveGain <= 1 || positiveCount < options.width);
        if (!allowReserve) reserved = nullptr;
        const auto slots = std::min(eligible, options.width);
        std::size_t explored = 0;
        const bool deferReservedAfterPositive =
            options.adaptiveZeroGainLookahead && options.width == 1 && positiveCount > 0 && reserved != nullptr;
        if (reserved && !deferReservedAfterPositive && Clock::now() < deadline && slots > 0) {
            const auto now = Clock::now();
            const auto share = (deadline - now) / static_cast<Clock::duration::rep>(slots);
            ++metrics.zeroGainReserved;
            ++explored;
            (void)expand(*reserved, now + share, "reserved_zero", explored,
                         options.causalZeroLookahead || options.filterLowYieldZeroLookahead);
        }
        for (const auto& move : moves) {
            const auto now = Clock::now();
            if (now >= deadline || move.gain < 0 || explored >= slots) break;
            if (&move == reserved) continue;
            if (move.gain == 0 && options.filterLowYieldZeroLookahead && !move.directRemoval &&
                move.unlockedMffc < 4 && move.newlySingleUse < 3) {
                continue;
            }
            const auto remainingSlots = slots - explored;
            const auto childDeadline =
                options.equalLookaheadShare
                    ? now + (deadline - now) / static_cast<Clock::duration::rep>(remainingSlots)
                    : deadline;
            ++explored;
            const bool causalOnly =
                move.gain == 0 && (options.causalZeroLookahead || options.filterLowYieldZeroLookahead);
            (void)expand(move, childDeadline, move.gain == 0 ? "zero" : "positive", explored, causalOnly);
        }
        if (deferReservedAfterPositive && Clock::now() < deadline) {
            ++metrics.zeroGainReserved;
            ++explored;
            (void)expand(*reserved, deadline, "reserved_zero", explored, true);
        }
        if (options.negativeLookaheadFloor < 0 && paths.empty() && Clock::now() < deadline) {
            const Move* bestNeg = nullptr;
            double bestNegScore = -1.0;
            for (const auto& move : moves) {
                if (move.gain >= 0) continue;
                if (move.gain < options.negativeLookaheadFloor) break;
                const bool isWire = std::holds_alternative<WireAlternative>(move.alternative);
                if (!isWire && move.unlockedMffc <= 0 && move.newlySingleUse == 0) continue;
                const double score = negMoveScore(move);
                if (!bestNeg || score > bestNegScore + 1e-12 ||
                    (std::abs(score - bestNegScore) <= 1e-12 && move.key < bestNeg->key)) {
                    bestNeg = &move;
                    bestNegScore = score;
                }
            }
            if (bestNeg) {
                ++metrics.negGainExplored;
                ++explored;
                const int bestNet = expand(*bestNeg, deadline, "negative_fallback", explored, true);
                auto& bucket = metrics.negBuckets[negBucketIndex(*bestNeg)];
                ++bucket.attempts;
                if (bestNet > 0) {
                    ++bucket.wins;
                    bucket.netGain += bestNet;
                }
            }
        }
        metrics.lookahead += elapsed(lookaheadStart);
    }
    std::sort(paths.begin(), paths.end(), [&](const Path& first, const Path& second) {
        if (first.gain != second.gain) return first.gain > second.gain;
        if (first.second.has_value() != second.second.has_value()) return !first.second;
        if (options.structuralTieBreak) {
            const auto firstAdded = first.first->addedGates + (first.second ? first.second->addedGates : 0u);
            const auto secondAdded = second.first->addedGates + (second.second ? second.second->addedGates : 0u);
            if (firstAdded != secondAdded) return firstAdded < secondAdded;
            if (first.first->directRemoval != second.first->directRemoval) return first.first->directRemoval;
        }
        if (first.first->key != second.first->key) return first.first->key < second.first->key;
        return first.second && first.second->key < second.second->key;
    });
    return chosen;
}

struct VerifiedMove {
    aig::Circuit circuit;
    std::vector<aig::NodeId> topo;
    std::string aigerBytes;
    std::vector<std::uint32_t> touched;
    std::vector<std::string> removed;
    std::string target;
    std::string at;
    std::string source;
};

std::optional<VerifiedMove> verifyMove(const Revision& parent, const Move& move, const OptimizeOptions& options,
                                       const EquivalenceChecker& checker, Clock::time_point deadline,
                                       OptimizeSummary& summary, Metrics& metrics, std::ostream& log) {
    if (Clock::now() >= deadline) return std::nullopt;
    Patch patch(parent);
    patch.add(move.alternative, options.absorbDominator);
    if (!patch.valid()) {
        if (patch.cycleRejected()) ++metrics.previewCycleRejected;
        return std::nullopt;
    }
    const auto& where = attachment(move.alternative);
    const auto serializedGateCount = [&](const aig::Circuit& c) -> int {
        return parent.aigMode ? static_cast<int>(c.stats().andGates) : static_cast<int>(aig::BenchWriter::gateCount(c));
    };
    if (options.checkpointOnlyCec) {
        patch.remove(where.target);
        if (!patch.valid()) {
            if (patch.cycleRejected()) ++metrics.previewCycleRejected;
            return std::nullopt;
        }
        const auto matStart = Clock::now();
        auto [child, childTopo] = patch.materializeWithTopo();
        metrics.materialize += elapsed(matStart);
        if (parent.gateCount() - patch.gateCount() != move.gain ||
            serializedGateCount(child) != patch.gateCount()) {
            log << "status=GainMismatch key=" << move.key << '\n';
            return std::nullopt;
        }
        return VerifiedMove{std::move(child), std::move(childTopo), {}, patch.affectedVariables(), patch.removedGates(),
                            parent.name(where.target.wire.destination), parent.name(where.dominator),
                            sources(parent, move.alternative)};
    }
    std::optional<aig::Circuit> addedStorage;
    const aig::Circuit* addedPtr = &parent.circuit();
    if (!move.directRemoval) {
        const auto matStart = Clock::now();
        addedStorage = patch.materialize();
        metrics.materialize += elapsed(matStart);
        addedPtr = &*addedStorage;
    }
    patch.remove(where.target);
    if (!patch.valid()) {
        if (patch.cycleRejected()) ++metrics.previewCycleRejected;
        return std::nullopt;
    }
    const auto matStart = Clock::now();
    auto [child, childTopo] = patch.materializeWithTopo();
    metrics.materialize += elapsed(matStart);
    if (parent.gateCount() - patch.gateCount() != move.gain ||
        serializedGateCount(child) != patch.gateCount()) {
        log << "status=GainMismatch key=" << move.key << '\n';
        return std::nullopt;
    }
    const auto start = Clock::now();
    const auto& parentAiger = parent.cachedAiger(metrics.aigerWrite);
    const auto childSerStart = Clock::now();
    auto childAiger = EquivalenceChecker::serializeBinaryAiger(child);
    metrics.aigerWrite += elapsed(childSerStart);
    const std::string* addedAiger = move.directRemoval ? &parentAiger : nullptr;
    const auto proof = checker.checkAll(
        {{&parent.circuit(), addedPtr, &parentAiger, addedAiger}, {addedPtr, &child, addedAiger, &childAiger}}, 10,
        deadline);
    const auto cecElapsed = elapsed(start);
    metrics.cec += cecElapsed;
    metrics.moveCec += cecElapsed;
    for (const auto& item : proof) {
        metrics.aigerWrite += item.aigerWriteSeconds;
        metrics.abcRun += item.abcRunSeconds;
    }
    summary.cecCalls += proof.size();
    log << "cec key=" << move.key << " addition=" << equivalenceVerdictName(proof[0].verdict)
        << " removal=" << equivalenceVerdictName(proof[1].verdict) << '\n';
    if (proof[0].verdict != EquivalenceVerdict::Equivalent || proof[1].verdict != EquivalenceVerdict::Equivalent) {
        return std::nullopt;
    }
    return VerifiedMove{std::move(child), std::move(childTopo), std::move(childAiger), patch.affectedVariables(),
                        patch.removedGates(), parent.name(where.target.wire.destination), parent.name(where.dominator),
                        sources(parent, move.alternative)};
}

bool sameBoundary(const aig::BenchBoundary& first, const aig::BenchBoundary& second) {
    if (first.inputs != second.inputs || first.outputs.size() != second.outputs.size() ||
        first.flipFlops.size() != second.flipFlops.size()) return false;
    for (std::size_t i = 0; i < first.outputs.size(); ++i) {
        if (first.outputs[i].name != second.outputs[i].name || first.outputs[i].poIndex != second.outputs[i].poIndex) return false;
    }
    for (std::size_t i = 0; i < first.flipFlops.size(); ++i) {
        const auto& a = first.flipFlops[i];
        const auto& b = second.flipFlops[i];
        if (a.q != b.q || a.d != b.d || a.dPoIndex != b.dPoIndex) return false;
    }
    return true;
}

bool sameAigerBoundary(const aig::AigerBoundary& first, const aig::AigerBoundary& second) {
    if (first.active != second.active || first.numPrimaryInputs != second.numPrimaryInputs ||
        first.numPrimaryOutputs != second.numPrimaryOutputs || first.latches.size() != second.latches.size()) {
        return false;
    }
    for (std::size_t i = 0; i < first.latches.size(); ++i) {
        const auto& a = first.latches[i];
        const auto& b = second.latches[i];
        if (a.qPiIndex != b.qPiIndex || a.dPoIndex != b.dPoIndex || a.init != b.init || a.symbol != b.symbol) {
            return false;
        }
    }
    return true;
}

enum class CheckpointOutcome { Published, TransientFailure, HardFailure };

struct CheckpointStats {
    double serializeSeconds = 0.0;
    double cecSeconds = 0.0;
};

CheckpointOutcome checkpoint(const aig::Circuit& original, const std::string& originalAiger, const aig::Circuit& child,
                             int expectedGates, const std::string& output, bool aigMode,
                             const EquivalenceChecker& checker, std::uint32_t timeoutSeconds,
                             Clock::time_point deadline, Clock::time_point started, OptimizeSummary& summary,
                             Metrics& metrics, CheckpointStats& lastStats, std::ostream& log) {
    if (Clock::now() >= deadline) return CheckpointOutcome::TransientFailure;
    const auto checkpointStart = Clock::now();
    const auto serializeStart = Clock::now();
    const auto text = aigMode ? aig::AagWriter::writeString(child) : aig::BenchWriter::write(child);
    const auto temporary = output + "." + std::to_string(Clock::now().time_since_epoch().count()) + ".tmp";
    const auto removeTemp = [&] {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
    };
    {
        std::ofstream file(temporary, std::ios::binary);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        if (!file) {
            removeTemp();
            metrics.serialize += elapsed(serializeStart);
            metrics.checkpoint += elapsed(checkpointStart);
            log << "status=CheckpointWriteFailed gate_count=" << expectedGates << '\n';
            return CheckpointOutcome::TransientFailure;
        }
    }
    std::optional<aig::Circuit> reloaded;
    try {
        reloaded = aigMode ? aig::AagParser::parseFile(temporary) : aig::BenchParser::parseFile(temporary);
    } catch (const std::exception& ex) {
        removeTemp();
        metrics.serialize += elapsed(serializeStart);
        metrics.checkpoint += elapsed(checkpointStart);
        log << "status=CheckpointReloadFailed gate_count=" << expectedGates << " message=" << ex.what() << '\n';
        return CheckpointOutcome::HardFailure;
    }
    const double serializeElapsed = elapsed(serializeStart);
    metrics.serialize += serializeElapsed;
    const int reloadedGates =
        aigMode ? static_cast<int>(reloaded->stats().andGates) : static_cast<int>(reloaded->stats().gateCount());
    const bool boundaryOk = aigMode ? sameAigerBoundary(original.aigerBoundary(), reloaded->aigerBoundary())
                                    : sameBoundary(original.benchBoundary(), reloaded->benchBoundary());
    if (reloadedGates != expectedGates || !boundaryOk) {
        removeTemp();
        log << "status=RoundTripMismatch expected_gates=" << expectedGates
            << " actual_gates=" << reloadedGates << " boundary_ok=" << boundaryOk << '\n';
        metrics.checkpoint += elapsed(checkpointStart);
        return CheckpointOutcome::HardFailure;
    }
    const auto start = Clock::now();
    const auto proof = checker.checkAll({{&original, &*reloaded, &originalAiger, nullptr}}, timeoutSeconds, deadline);
    const auto result = proof.empty() ? EquivalenceResult{} : proof.front();
    const auto cecElapsed = elapsed(start);
    metrics.cec += cecElapsed;
    metrics.checkpointCec += cecElapsed;
    metrics.aigerWrite += result.aigerWriteSeconds;
    metrics.abcRun += result.abcRunSeconds;
    ++summary.cecCalls;
    lastStats.serializeSeconds = serializeElapsed;
    lastStats.cecSeconds = cecElapsed;
    const auto report = [&](bool published) {
        log << "checkpoint gate_count=" << expectedGates << " cec=" << equivalenceVerdictName(result.verdict)
            << " published=" << published << " elapsed_s=" << elapsed(started) << '\n';
    };
    if (result.verdict != EquivalenceVerdict::Equivalent || Clock::now() >= deadline) {
        removeTemp();
        report(false);
        metrics.checkpoint += elapsed(checkpointStart);
        if (result.verdict == EquivalenceVerdict::NotEquivalent ||
            result.verdict == EquivalenceVerdict::InvalidInput) {
            return CheckpointOutcome::HardFailure;
        }
        return CheckpointOutcome::TransientFailure;
    }
    const auto renameStart = Clock::now();
    std::error_code error;
    std::filesystem::rename(temporary, output, error);
    if (error) {
        removeTemp();
        metrics.serialize += elapsed(renameStart);
        metrics.checkpoint += elapsed(checkpointStart);
        log << "status=CheckpointRenameFailed gate_count=" << expectedGates << " message=" << error.message() << '\n';
        return CheckpointOutcome::TransientFailure;
    }
    metrics.serialize += elapsed(renameStart);
    report(true);
    metrics.checkpoint += elapsed(checkpointStart);
    return CheckpointOutcome::Published;
}

void dumpAigHotspots(const std::string& aagPath, const std::string& outPath,
                     const std::unordered_map<std::uint32_t, std::uint32_t>& zeroHits,
                     const std::unordered_map<std::uint32_t, std::uint32_t>& posHits) {
    if (outPath.empty() || !std::filesystem::exists(aagPath)) return;
    const auto circuit = aig::AagParser::parseFile(aagPath);
    const auto& nodes = circuit.nodes();
    const std::size_t n = nodes.size();
    std::vector<aig::NodeId> varToNode(circuit.stats().maxAigVar + 1, n);
    for (aig::NodeId id = 0; id < n; ++id) {
        if (nodes[id].aagVar < varToNode.size()) varToNode[nodes[id].aagVar] = id;
    }
    auto litNode = [&](aig::Literal lit) -> aig::NodeId {
        if (lit.isConstant()) return n;
        const auto v = lit.variable();
        return v < varToNode.size() ? varToNode[v] : n;
    };
    std::vector<int> refs(n, 0);
    for (aig::NodeId id = 0; id < n; ++id) {
        if (!nodes[id].isLogic()) continue;
        for (const auto lit : nodes[id].inputLiterals()) {
            const auto u = litNode(lit);
            if (u < n) ++refs[u];
        }
    }
    for (const auto lit : circuit.primaryOutputs()) {
        const auto u = litNode(lit);
        if (u < n) ++refs[u];
    }

    // Bounded MFFC size helper (temporarily decrements refs, restores immediately)
    auto computeMffc = [&](aig::NodeId root) -> int {
        constexpr int kCap = 32;
        std::vector<aig::NodeId> stack;
        std::vector<aig::NodeId> decremented;
        stack.push_back(root);
        int size = 1;
        while (!stack.empty() && size < kCap) {
            const auto u = stack.back();
            stack.pop_back();
            for (const auto lit : nodes[u].inputLiterals()) {
                const auto v = litNode(lit);
                if (v >= n || !nodes[v].isLogic()) continue;
                --refs[v];
                decremented.push_back(v);
                if (refs[v] == 0) {
                    ++size;
                    stack.push_back(v);
                }
            }
        }
        for (const auto v : decremented) ++refs[v];
        return size;
    };

    // Bounded 4-hop fanin cone collector for fast structural reconvergence counting
    auto collectCone = [&](aig::NodeId start, std::vector<aig::NodeId>& outCone) {
        outCone.clear();
        if (start >= n) return;
        std::vector<std::pair<aig::NodeId, int>> q;
        q.emplace_back(start, 0);
        outCone.push_back(start);
        for (std::size_t head = 0; head < q.size() && outCone.size() < 24; ++head) {
            const auto [u, d] = q[head];
            if (d >= 4 || !nodes[u].isLogic()) continue;
            for (const auto lit : nodes[u].inputLiterals()) {
                const auto v = litNode(lit);
                if (v >= n) continue;
                if (std::find(outCone.begin(), outCone.end(), v) == outCone.end()) {
                    outCone.push_back(v);
                    q.emplace_back(v, d + 1);
                }
            }
        }
    };

    std::ofstream out(outPath);
    if (!out) return;
    out << "aag_var\tmffc_size\tfanout\treconvergent\tzero_hits\tpos_hits\n";
    std::vector<aig::NodeId> c0, c1;
    c0.reserve(32);
    c1.reserve(32);
    for (aig::NodeId id = 0; id < n; ++id) {
        if (!nodes[id].isLogic() || nodes[id].aagVar == 0) continue;
        const int mffc = computeMffc(id);
        const int fo = refs[id];
        int reconv = 0;
        const auto inLits = nodes[id].inputLiterals();
        if (inLits.size() == 2) {
            collectCone(litNode(inLits[0]), c0);
            collectCone(litNode(inLits[1]), c1);
            for (const auto u : c0) {
                if (std::find(c1.begin(), c1.end(), u) != c1.end()) ++reconv;
            }
        }
        const auto var = nodes[id].aagVar;
        const auto zit = zeroHits.find(var);
        const auto pit = posHits.find(var);
        out << var << '\t' << mffc << '\t' << fo << '\t' << reconv << '\t'
            << (zit != zeroHits.end() ? zit->second : 0u) << '\t'
            << (pit != posHits.end() ? pit->second : 0u) << '\n';
    }
}

std::string formatTraceMove(const Move& move, const VerifiedMove& verified, std::size_t round, int hop, int total,
                            const char* policy, bool checkpointOnlyCec) {
    const auto& target = attachment(move.alternative).target;
    std::string line;
    line.reserve(160);
    line += std::to_string(round);
    line.push_back('\t');
    line += policy;
    line.push_back('\t');
    line += std::to_string(hop);
    line.push_back('\t');
    line += verified.target;
    line.push_back('\t');
    line += std::to_string(int(target.wire.inputPin));
    line += "\tsa";
    line += std::to_string(int(target.stuckAt));
    line.push_back('\t');
    line += alternativeKind(move.alternative);
    line.push_back('\t');
    line += verified.at;
    line.push_back('\t');
    line += verified.source;
    line.push_back('\t');
    line += std::to_string(move.gain);
    line.push_back('\t');
    line += std::to_string(total);
    line.push_back('\t');
    line += join(verified.removed);
    line.push_back('\t');
    line += move.key;
    line += checkpointOnlyCec ? "\tdeferred\tdeferred\t" : "\tequivalent\tequivalent\t";
    line += move.stage;
    line.push_back('\n');
    return line;
}

OptimizeSummary optimize(aig::Circuit circuit, const OptimizeOptions& options, std::ostream& log,
                         const std::string& output, Clock::time_point started) {
    if (!std::isfinite(options.limitSeconds) || options.limitSeconds <= 0 ||
        !std::isfinite(options.roundBudgetSeconds) || options.roundBudgetSeconds <= 0 ||
        !std::isfinite(options.checkpointIntervalSeconds) || options.checkpointIntervalSeconds < 0 ||
        !std::isfinite(options.stallSeconds) || options.stallSeconds < 0 ||
        options.negativeLookaheadFloor > 0 || options.negativeLookaheadFloor < -4 ||
        options.checkpointEveryCommits == 0 || options.batch1 == 0 || options.batch2 == 0 || options.width == 0 ||
        options.cecShortlist == 0 || options.maxAlternatives == 0) {
        throw std::invalid_argument("optimizer needs a positive finite time and nonzero search limits");
    }
    OptimizeSummary summary;
    summary.status = "NoCertifiedResult";
    const auto deadline = started + seconds(options.limitSeconds);
    const auto verifyUntil = deadline - seconds(std::min(0.25, options.limitSeconds * 0.08));
    const double baseReserve = std::min(options.checkpointEveryCommits > 1 ? 5.0 : 3.0, options.limitSeconds * 0.2);
    CheckpointStats lastCkptStats;
    const auto currentSearchUntil = [&]() {
        const double adaptive =
            std::max(baseReserve, 3.0 * lastCkptStats.cecSeconds + lastCkptStats.serializeSeconds + 1.0);
        const double maxReserve = std::max(baseReserve, options.limitSeconds * 0.15);
        return deadline - seconds(std::min(adaptive, maxReserve));
    };
    const auto currentCkptTimeout = [&]() -> std::uint32_t {
        const double needed = std::max(10.0, 3.0 * lastCkptStats.cecSeconds + 5.0);
        return static_cast<std::uint32_t>(std::ceil(std::min(needed, 60.0)));
    };
    const bool aigMode =
        options.format == OptimizeOptions::Format::Aag ||
        (options.format == OptimizeOptions::Format::Auto && circuit.aigerBoundary().active);
    const std::size_t hwThreads = std::max<std::size_t>(1, std::thread::hardware_concurrency());
    const std::size_t effectiveThreads =
        options.threads == 0 ? std::min<std::size_t>(hwThreads, 8) : options.threads;
    ThreadPool pool(effectiveThreads);
    auto current = std::make_unique<Revision>(std::move(circuit), options.cacheDominatorProjections, aigMode,
                                              std::string{}, options.enableSimFilter, options.seed);
    const auto original = current->circuit().clone();
    summary.gatesBefore = static_cast<std::size_t>(current->gateCount());
    summary.gatesAfter = summary.gatesBefore;
    Metrics metrics;
    metrics.simBuild += current->simBuildSeconds;
    const auto originalAiger = current->cachedAiger(metrics.aigerWrite);
    EquivalenceChecker checker;
    std::ofstream candidatesFile;
    std::ostream* candidates = nullptr;
    if (!options.compactLogs) {
        candidatesFile.open(output + ".candidates.tsv");
        if (!candidatesFile) throw std::runtime_error("cannot open optimizer logs");
        candidatesFile << "round\thop\tparent_key\ttarget_gate\tpin\tpolarity\talt_kind\tattachment\talt_sources\t"
                          "preview_gain\tdeleted_gates\tstatus\tkey\tstage\n";
        candidates = &candidatesFile;
    }
    std::ofstream trace(output + ".rounds.tsv");
    if (!trace) throw std::runtime_error("cannot open optimizer logs");
    trace << "round\tpolicy\thop\ttarget_gate\tpin\tpolarity\talt_kind\tattachment\talt_sources\t"
             "gain\tpath_gain\tdeleted_gates\tkey\taddition_cec\tremoval_cec\tstage\n";
    std::ofstream tiers;
    if (!options.compactLogs && options.gateSearch == OptimizeOptions::GateSearch::Tiered &&
        options.alternatives != OptimizeOptions::Alternatives::Wire) {
        tiers.open(output + ".tiers.tsv");
        if (!tiers) throw std::runtime_error("cannot open tiered search log");
        tiers << "round\thop\tparent_key\ttarget_gate\tpin\tpolarity\tattachment\trelease_hint\t"
                 "available_roots\tsignaled_roots\tshallow_gain\tprevious_batch_best\texpected_gain_per_s\t"
                 "requested_roots\tmarginal_gain\tdeep_s\tstatus\n";
        metrics.tierLog = &tiers;
    }
    std::ofstream lookaheadTrace;
    if (options.policy == OptimizeOptions::Policy::Lookahead2) {
        lookaheadTrace.open(output + ".lookahead.tsv");
        if (!lookaheadTrace) throw std::runtime_error("cannot open lookahead log");
        lookaheadTrace << "round\tslot\tchild_kind\tmove_gain\tbudget_s\tactual_s\trebuild_s\t"
                          "pins_consumed\tpins_total\ttruncated\tbest_second_gain\tbest_path_gain\tmove_key\n";
        metrics.lookaheadLog = &lookaheadTrace;
    }
    if (checkpoint(original, originalAiger, current->circuit(), current->gateCount(), output, aigMode, checker,
                   currentCkptTimeout(), verifyUntil, started, summary, metrics, lastCkptStats,
                   log) != CheckpointOutcome::Published) {
        return summary;
    }
    summary.status = "CertifiedBaseline";
    auto lastCheckpointAt = Clock::now();
    auto lastBestImprovementAt = Clock::now();
    auto lastBacktrackAt = started;
    std::size_t inMemoryCommits = 0;
    std::size_t commitsSinceCheckpoint = 0;
    std::size_t passCommits = 0;
    std::size_t passNumber = 1;
    std::size_t revisionId = 0;
    std::size_t bestCertifiedGates = summary.gatesBefore;
    std::size_t bestSeenGates = summary.gatesBefore;
    bool currentBacktrackWon = false;
    aig::Circuit lastCertifiedCircuit = original.clone();
    std::size_t lastCertifiedCommits = 0;
    std::size_t consecutiveEmptyRounds = 0;
    std::size_t consecutiveCommits = 0;
    std::size_t currentBatch1 = options.batch1;
    std::size_t commitsSinceBranchSave = 0;
    bool periodicHardFailure = false;
    analysis::CexPatternBank cexBank;
    std::unordered_map<std::uint32_t, std::uint32_t> hotspotZeroHits;
    std::unordered_map<std::uint32_t, std::uint32_t> hotspotPosHits;
    std::uint64_t cexRng = static_cast<std::uint64_t>(options.seed) * 0x9e3779b97f4a7c15ULL + 0x517cc1b727220a95ULL;
    if (options.enableSimFilter) {
        cexBank.init(current->circuit().primaryInputIds().size(), cexRng);
    }
    struct SavedPath {
        Move first;
        std::optional<Move> second;
        int gain = 0;
    };
    struct BranchPoint {
        aig::Circuit circuit;
        std::size_t revisionId = 0;
        std::size_t round = 0;
        int gates = 0;
        std::vector<SavedPath> untried;
        std::uint32_t seed = 1;
    };
    std::deque<BranchPoint> branchStack;
    std::set<std::tuple<std::size_t, std::string, std::string>> triedBacktrackPaths;
    std::vector<std::string> pendingTrace;
    const auto flushPendingTrace = [&]() {
        for (const auto& line : pendingTrace) trace << line;
        pendingTrace.clear();
        trace.flush();
    };
    const auto publishCurrentCheckpoint = [&]() -> CheckpointOutcome {
        const auto count = current->gateCount();
        if (static_cast<std::size_t>(count) >= bestCertifiedGates) {
            return CheckpointOutcome::Published;
        }
        const auto outcome = checkpoint(original, originalAiger, current->circuit(), count, output, aigMode, checker,
                                        currentCkptTimeout(), verifyUntil, started, summary, metrics, lastCkptStats,
                                        log);
        if (outcome == CheckpointOutcome::Published) {
            flushPendingTrace();
            lastCheckpointAt = Clock::now();
            commitsSinceCheckpoint = 0;
            bestCertifiedGates = static_cast<std::size_t>(count);
            lastCertifiedCircuit = current->circuit().clone();
            lastCertifiedCommits = inMemoryCommits;
            summary.gatesAfter = bestCertifiedGates;
            summary.commits = inMemoryCommits;
            summary.status = "CertifiedImprovement";
        }
        return outcome;
    };
    const auto indexStart = Clock::now();
    PinQueue queue(*current, options.seed);
    metrics.scheduling += elapsed(indexStart);
    const char* policy = options.policy == OptimizeOptions::Policy::Greedy ? "greedy" : "lookahead2";
    const auto rollbackToLastCertified = [&](const char* reason) {
        const auto badGates = current->gateCount();
        const auto droppedCommits = commitsSinceCheckpoint;
        pendingTrace.clear();
        const auto rebStart = Clock::now();
        current = std::make_unique<Revision>(lastCertifiedCircuit.clone(), options.cacheDominatorProjections, aigMode);
        ++revisionId;
        const double rebS = elapsed(rebStart);
        metrics.revisionRebuild += rebS;
        ++metrics.revisionRebuilds;
        metrics.commitRebuild += rebS;
        ++metrics.commitRebuilds;
        inMemoryCommits = lastCertifiedCommits;
        commitsSinceCheckpoint = 0;
        bestSeenGates = bestCertifiedGates;
        ++metrics.checkpointRollbacks;
        const auto qStart = Clock::now();
        queue = PinQueue(*current, options.seed + static_cast<std::uint32_t>(metrics.checkpointRollbacks * 31 + passNumber));
        metrics.scheduling += elapsed(qStart);
        log << "status=CheckpointRollback reason=" << reason << " certified_gates=" << bestCertifiedGates
            << " bad_gates=" << badGates << " dropped_commits=" << droppedCommits
            << " rollbacks=" << metrics.checkpointRollbacks << " elapsed_s=" << elapsed(started) << '\n';
        if (metrics.checkpointRollbacks >= 3) {
            periodicHardFailure = true;
        }
    };
    const auto tryBacktrack = [&]() -> bool {
        if (options.backtrackDepth == 0 || metrics.backtracks >= options.maxBacktracks || branchStack.empty()) {
            return false;
        }
        if (commitsSinceCheckpoint > 0 && static_cast<std::size_t>(current->gateCount()) < bestCertifiedGates &&
            !periodicHardFailure) {
            const auto outcome = publishCurrentCheckpoint();
            if (outcome == CheckpointOutcome::HardFailure) {
                if (options.checkpointOnlyCec) {
                    rollbackToLastCertified("BacktrackPreCheckpoint");
                } else {
                    periodicHardFailure = true;
                }
                return false;
            }
            if (outcome != CheckpointOutcome::Published) {
                return false;
            }
        }
        while (!branchStack.empty() && Clock::now() < currentSearchUntil()) {
            auto bp = std::move(branchStack.back());
            branchStack.pop_back();
            while (!bp.untried.empty() && Clock::now() < currentSearchUntil()) {
                auto alt = std::move(bp.untried.front());
                bp.untried.erase(bp.untried.begin());
                const std::string secondKey = alt.second ? alt.second->key : std::string{};
                if (!triedBacktrackPaths.emplace(bp.revisionId, alt.first.key, secondKey).second) {
                    continue;
                }
                const auto rebuildStart = Clock::now();
                auto restored =
                    std::make_unique<Revision>(bp.circuit.clone(), options.cacheDominatorProjections, aigMode);
                const double r0 = elapsed(rebuildStart);
                metrics.revisionRebuild += r0;
                ++metrics.revisionRebuilds;
                metrics.commitRebuild += r0;
                ++metrics.commitRebuilds;
                const auto moveDeadline = currentSearchUntil();
                auto one = verifyMove(*restored, alt.first, options, checker, moveDeadline, summary, metrics, log);
                if (!one) continue;
                const auto reb1 = Clock::now();
                auto child = std::make_unique<Revision>(
                    std::move(one->circuit), options.cacheDominatorProjections, aigMode, std::move(one->aigerBytes),
                    options.enableSimFilter, static_cast<std::uint64_t>(options.seed) + revisionId + 1,
                    std::move(one->topo));
                const double r1 = elapsed(reb1);
                metrics.revisionRebuild += r1;
                ++metrics.revisionRebuilds;
                metrics.commitRebuild += r1;
                ++metrics.commitRebuilds;
                std::optional<VerifiedMove> two;
                if (alt.second) {
                    const auto& w2 = attachment(alt.second->alternative);
                    const auto dst = w2.target.wire.destination;
                    const auto dom2 = w2.dominator;
                    const auto& cNodes = child->circuit().nodes();
                    if (dst >= cNodes.size() || !cNodes[dst].isLogic() ||
                        w2.target.wire.inputPin >= cNodes[dst].inputLiterals().size() ||
                        dom2 >= cNodes.size() || !cNodes[dom2].isLogic()) {
                        continue;
                    }
                    two = verifyMove(*child, *alt.second, options, checker, moveDeadline, summary, metrics, log);
                    if (!two) continue;
                    const auto reb2 = Clock::now();
                    child = std::make_unique<Revision>(
                        std::move(two->circuit), options.cacheDominatorProjections, aigMode, std::move(two->aigerBytes),
                        options.enableSimFilter, static_cast<std::uint64_t>(options.seed) + revisionId + 2,
                        std::move(two->topo));
                    const double r2 = elapsed(reb2);
                    metrics.revisionRebuild += r2;
                    ++metrics.revisionRebuilds;
                    metrics.commitRebuild += r2;
                    ++metrics.commitRebuilds;
                }
                const auto count = child->gateCount();
                if (restored->gateCount() - count != alt.gain) continue;
                if (!bp.untried.empty()) branchStack.push_back(std::move(bp));
                const auto fromGates = current->gateCount();
                const auto steps = alt.second ? 2u : 1u;
                pendingTrace.clear();
                pendingTrace.push_back(
                    formatTraceMove(alt.first, *one, summary.rounds, 1, alt.gain, policy, options.checkpointOnlyCec));
                if (two) {
                    pendingTrace.push_back(formatTraceMove(*alt.second, *two, summary.rounds, 2, alt.gain, policy,
                                                           options.checkpointOnlyCec));
                }
                current = std::move(child);
                ++revisionId;
                inMemoryCommits += steps;
                commitsSinceCheckpoint = steps;
                passCommits = steps;
                consecutiveEmptyRounds = 0;
                consecutiveCommits = 1;
                currentBatch1 = options.batch1;
                ++metrics.backtracks;
                currentBacktrackWon = false;
                lastBacktrackAt = Clock::now();
                const auto qStart = Clock::now();
                queue = PinQueue(*current, options.seed + static_cast<std::uint32_t>(metrics.backtracks * 17 + passNumber));
                metrics.scheduling += elapsed(qStart);
                if (static_cast<std::size_t>(count) < bestSeenGates) {
                    bestSeenGates = static_cast<std::size_t>(count);
                    lastBestImprovementAt = Clock::now();
                    if (bestSeenGates < bestCertifiedGates) {
                        ++metrics.postBacktrackImprovements;
                        if (!currentBacktrackWon) {
                            currentBacktrackWon = true;
                            ++metrics.backtrackWins;
                        }
                    }
                }
                log << "backtrack=" << metrics.backtracks << " round=" << summary.rounds << " from_gates=" << fromGates
                    << " restored_gates=" << restored->gateCount() << " to_gates=" << count
                    << " best_certified=" << bestCertifiedGates << " alt_key=" << alt.first.key
                    << " elapsed_s=" << elapsed(started) << '\n';
                return true;
            }
        }
        return false;
    };
    while (Clock::now() < currentSearchUntil() && !periodicHardFailure &&
           (options.maxCommits == 0 || inMemoryCommits < options.maxCommits)) {
        if (options.stallSeconds > 0.0 && elapsed(lastBestImprovementAt) >= options.stallSeconds) {
            log << "status=StallStop stall_s=" << elapsed(lastBestImprovementAt)
                << " best_gates=" << bestSeenGates << " certified_gates=" << bestCertifiedGates
                << " elapsed_s=" << elapsed(started) << '\n';
            break;
        }
        const auto searchUntil = currentSearchUntil();
        if (options.backtrackDepth > 0 &&
            (consecutiveEmptyRounds >= options.backtrackStallRounds ||
             (options.stallSeconds > 0.0 && elapsed(lastBestImprovementAt) >= options.stallSeconds * 0.5 &&
              elapsed(lastBacktrackAt) >= std::max(30.0, options.stallSeconds * 0.15)))) {
            if (tryBacktrack()) continue;
        }
        const auto queueStart = Clock::now();
        auto pins = queue.take(currentBatch1);
        if (pins.empty()) {
            if (options.multiPass && passCommits > 0 && Clock::now() < searchUntil) {
                ++passNumber;
                passCommits = 0;
                queue = PinQueue(*current, options.seed + static_cast<std::uint32_t>(passNumber - 1));
                pins = queue.take(currentBatch1);
                log << "pass=" << passNumber << " gates=" << current->gateCount()
                    << " certified_gates=" << summary.gatesAfter << " elapsed_s=" << elapsed(started) << '\n';
            }
            metrics.scheduling += elapsed(queueStart);
            if (pins.empty()) {
                if (tryBacktrack()) continue;
                break;
            }
        } else {
            metrics.scheduling += elapsed(queueStart);
        }
        ++summary.rounds;
        const auto batchUntil = std::min(searchUntil, Clock::now() + seconds(options.roundBudgetSeconds));
        const auto firstUntil = options.policy == OptimizeOptions::Policy::Lookahead2
                                    ? std::min(batchUntil, Clock::now() + seconds(options.roundBudgetSeconds * 0.5))
                                    : batchUntil;
        const bool allowLateDeep = options.lateDeepSearch && (passNumber >= 2 || consecutiveEmptyRounds >= 6);
        const bool fullDualPolarity = options.dualDominatorPolarity && (passNumber >= 2 || consecutiveEmptyRounds >= 4);
        auto first = searchPins(*current, pins, options, firstUntil, summary.rounds, 1,
                                "revision:" + std::to_string(inMemoryCommits), metrics, candidates, allowLateDeep,
                                fullDualPolarity, &pool);
        if (options.enableSimFilter && !first.cexSamples.empty()) {
            for (const auto& sample : first.cexSamples) {
                cexBank.injectPartial(sample, cexRng);
                ++metrics.cexHarvested;
            }
        }
        const bool allowLookaheadThisRound =
            options.lookaheadStallRounds == 0 ||
            (consecutiveEmptyRounds > 0 && (consecutiveEmptyRounds % options.lookaheadStallRounds == 0));
        auto chosen = choosePaths(first.moves, pins, *current, queue, options, batchUntil,
                                  summary.rounds, metrics, candidates, fullDualPolarity, &pool,
                                  allowLookaheadThisRound, options.enableSimFilter ? &cexBank : nullptr);
        const auto& paths = chosen.paths;
        for (std::size_t i = first.consumed; i < pins.size(); ++i) queue.retry(*current, pins[i]);
        bool accepted = false;
        std::size_t attempts = 0;

        // Disjoint-cone multi-move sparse batch commit in Greedy / greedyOnPositive checkpoint-only AIG mode (DAC'24 idea).
        if ((options.policy == OptimizeOptions::Policy::Greedy || options.greedyOnPositive) &&
            options.checkpointOnlyCec && aigMode && options.maxBatchCommit > 1 && paths.size() > 1 &&
            options.checkpointEveryCommits > 1) {
            const auto& circ = current->circuit();
            const auto& nodes = circ.nodes();
            const std::size_t nNodes = nodes.size();
            std::vector<std::uint8_t> blockedTfo(nNodes, 0);
            std::vector<std::uint8_t> blockedTfi(nNodes, 0);
            std::vector<std::uint8_t> blockedMod(nNodes, 0);
            std::vector<std::uint32_t> visitStamp(nNodes, 0);
            std::uint32_t curStamp = 0;

            const auto collectMoveCones = [&](const Move& mv, std::vector<aig::NodeId>& tfoOut,
                                              std::vector<aig::NodeId>& tfiOut) {
                tfoOut.clear();
                tfiOut.clear();
                const auto& where = attachment(mv.alternative);
                // TFO(target_dest) U TFO(dominator)
                ++curStamp;
                std::vector<aig::NodeId> stk;
                auto pushTfo = [&](aig::NodeId id) {
                    if (id < nNodes && visitStamp[id] != curStamp) {
                        visitStamp[id] = curStamp;
                        stk.push_back(id);
                    }
                };
                pushTfo(where.target.wire.destination);
                pushTfo(where.dominator);
                while (!stk.empty()) {
                    const auto u = stk.back();
                    stk.pop_back();
                    tfoOut.push_back(u);
                    for (const auto w : circ.fanoutWires(u)) {
                        pushTfo(w.destination);
                    }
                }
                // TFI(target_dest) U TFI(dominator) U TFI(sources)
                ++curStamp;
                auto pushTfi = [&](aig::NodeId id) {
                    if (id < nNodes && visitStamp[id] != curStamp) {
                        visitStamp[id] = curStamp;
                        stk.push_back(id);
                    }
                };
                auto pushLit = [&](aig::Literal lit) {
                    if (!lit.isConstant()) {
                        const auto id = circ.findNodeByAigVar(lit.variable());
                        if (id != aig::kInvalidNodeId) pushTfi(id);
                    }
                };
                pushTfi(where.target.wire.destination);
                pushTfi(where.dominator);
                if (const auto* wireAlt = std::get_if<WireAlternative>(&mv.alternative)) {
                    pushLit(wireAlt->source);
                } else if (const auto* gateAlt = std::get_if<GateAlternative>(&mv.alternative)) {
                    for (const auto lit : gateAlt->conjunction) pushLit(lit);
                    for (const auto lit : gateAlt->disjunction) pushLit(lit);
                }
                while (!stk.empty()) {
                    const auto u = stk.back();
                    stk.pop_back();
                    tfiOut.push_back(u);
                    if (nodes[u].isAnd()) {
                        const auto& in = nodes[u].andInputs();
                        pushLit(in.left);
                        pushLit(in.right);
                    } else if (nodes[u].isLogic()) {
                        for (const auto lit : nodes[u].inputLiterals()) pushLit(lit);
                    }
                }
            };

            std::optional<Patch> batchPatch;
            struct BatchEntry {
                const Move* mv = nullptr;
                int actualGain = 0;
                std::string targetName;
                std::string domName;
                std::string srcNames;
            };
            std::vector<BatchEntry> batchEntries;
            std::vector<aig::NodeId> tfoTmp, tfiTmp;
            const auto moveDeadline = currentSearchUntil();

            for (std::size_t pi = 0; pi < paths.size() && batchEntries.size() < options.maxBatchCommit; ++pi) {
                if (Clock::now() >= moveDeadline) break;
                const auto& p = paths[pi];
                if (p.second || p.gain <= 0) continue;
                if (options.maxCommits != 0 && inMemoryCommits + batchEntries.size() + 1 > options.maxCommits) break;
                const auto& mv = *p.first;
                collectMoveCones(mv, tfoTmp, tfiTmp);
                bool conflict = false;
                if (!batchEntries.empty()) {
                    for (const auto u : tfoTmp) {
                        if (blockedTfo[u] || blockedTfi[u] || blockedMod[u]) {
                            conflict = true;
                            break;
                        }
                    }
                    if (!conflict) {
                        for (const auto u : tfiTmp) {
                            if (blockedTfo[u] || blockedMod[u]) {
                                conflict = true;
                                break;
                            }
                        }
                    }
                }
                if (conflict) continue;

                Patch candPatch = batchPatch ? *batchPatch : Patch(*current);
                const int beforeG = candPatch.gateCount();
                candPatch.add(mv.alternative, options.absorbDominator);
                if (!candPatch.valid()) {
                    if (candPatch.cycleRejected()) ++metrics.previewCycleRejected;
                    continue;
                }
                const auto& where = attachment(mv.alternative);
                candPatch.remove(where.target);
                if (!candPatch.valid()) {
                    if (candPatch.cycleRejected()) ++metrics.previewCycleRejected;
                    continue;
                }
                const int actualGain = beforeG - candPatch.gateCount();
                if (actualGain <= 0) continue;

                batchPatch.emplace(std::move(candPatch));
                for (const auto u : tfoTmp) blockedTfo[u] = 1;
                for (const auto u : tfiTmp) blockedTfi[u] = 1;
                for (const auto var : batchPatch->affectedVariables()) {
                    const auto id = circ.findNodeByAigVar(var);
                    if (id != aig::kInvalidNodeId && id < nNodes) blockedMod[id] = 1;
                }
                batchEntries.push_back({&mv, actualGain, current->name(where.target.wire.destination),
                                        current->name(where.dominator), sources(*current, mv.alternative)});
            }

            if (batchEntries.size() >= 2 && batchPatch) {
                const auto matStart = Clock::now();
                auto [childCircuit, childTopo] = batchPatch->materializeWithTopo();
                metrics.materialize += elapsed(matStart);
                const int count = batchPatch->gateCount();
                if (static_cast<int>(childCircuit.stats().andGates) == count && count < current->gateCount()) {
                    auto touched = batchPatch->affectedVariables();
                    const auto rebStart = Clock::now();
                    auto child = std::make_unique<Revision>(
                        std::move(childCircuit), options.cacheDominatorProjections, aigMode, std::string{},
                        options.enableSimFilter, static_cast<std::uint64_t>(options.seed) + revisionId + 1,
                        std::move(childTopo), options.enableSimFilter ? &cexBank : nullptr);
                    const double r1 = elapsed(rebStart);
                    metrics.revisionRebuild += r1;
                    ++metrics.revisionRebuilds;
                    metrics.commitRebuild += r1;
                    ++metrics.commitRebuilds;
                    metrics.simBuild += child->simBuildSeconds;
                    ++metrics.batchRounds;
                    metrics.batchExtraCommits += batchEntries.size() - 1;

                    for (const auto& be : batchEntries) {
                        const auto& mv = *be.mv;
                        VerifiedMove dummyVm{aig::Circuit{}, {}, {}, {}, {}, be.targetName, be.domName, be.srcNames};
                        pendingTrace.push_back(formatTraceMove(mv, dummyVm, summary.rounds, 1, be.actualGain, policy,
                                                               options.checkpointOnlyCec));
                        metrics.directRedundancyCommitted += mv.directRemoval;
                        metrics.zeroWrapperCommitted += (mv.addedGates == 0);
                        metrics.sa1Committed += (attachment(mv.alternative).dominatorStuckAt == analysis::StuckAt::One);
                        metrics.commitStrashHits += (mv.strashHits > 0);
                        metrics.commitAssocStrashHits += (mv.assocStrashHits > 0);
                        metrics.pairCommitted +=
                            (std::holds_alternative<GateAlternative>(mv.alternative) &&
                             attachment(mv.alternative).evidence == "Pair-Probe");
                    }
                    const auto updateStart = Clock::now();
                    queue.refresh(*current, *child, touched);
                    metrics.scheduling += elapsed(updateStart);
                    current = std::move(child);
                    ++revisionId;
                    const auto steps = batchEntries.size();
                    inMemoryCommits += steps;
                    passCommits += steps;
                    commitsSinceBranchSave += steps;
                    commitsSinceCheckpoint += steps;
                    if (static_cast<std::size_t>(count) < bestSeenGates) {
                        bestSeenGates = static_cast<std::size_t>(count);
                        lastBestImprovementAt = Clock::now();
                    }
                    accepted = true;
                    const bool strictlyBetter = static_cast<std::size_t>(count) < bestCertifiedGates;
                    const bool countDue = commitsSinceCheckpoint >= options.checkpointEveryCommits;
                    const bool intervalDue = options.checkpointIntervalSeconds > 0.0 &&
                                             elapsed(lastCheckpointAt) >= options.checkpointIntervalSeconds;
                    const bool capReached = options.maxCommits != 0 && inMemoryCommits >= options.maxCommits;
                    if (strictlyBetter && (countDue || intervalDue || capReached)) {
                        const auto outcome = publishCurrentCheckpoint();
                        if (outcome == CheckpointOutcome::HardFailure) {
                            rollbackToLastCertified("periodic_checkpoint_hard_failure");
                            periodicHardFailure = true;
                        }
                    }
                }
            }
        }

        for (std::size_t pathIdx = 0; !accepted && pathIdx < paths.size(); ++pathIdx) {
            const auto& path = paths[pathIdx];
            const auto moveDeadline = currentSearchUntil();
            if (Clock::now() >= moveDeadline || attempts >= options.cecShortlist) break;
            const auto steps = path.second ? 2u : 1u;
            if (options.maxCommits != 0 && inMemoryCommits + steps > options.maxCommits) continue;
            ++attempts;
            std::optional<VerifiedMove> one;
            std::unique_ptr<Revision> child;
            if (options.checkpointOnlyCec && chosen.cachedChild && chosen.cachedMove == path.first) {
                const int cachedCount = chosen.cachedChild->gateCount();
                const int serCount =
                    aigMode ? static_cast<int>(chosen.cachedChild->circuit().stats().andGates)
                            : static_cast<int>(aig::BenchWriter::gateCount(chosen.cachedChild->circuit()));
                if (current->gateCount() - cachedCount == path.first->gain && serCount == cachedCount) {
                    const auto& where = attachment(path.first->alternative);
                    child = std::move(chosen.cachedChild);
                    one = VerifiedMove{aig::Circuit{}, {}, {}, std::move(chosen.cachedTouched),
                                       std::move(chosen.cachedRemoved),
                                       current->name(where.target.wire.destination), current->name(where.dominator),
                                       sources(*current, path.first->alternative)};
                } else {
                    log << "status=GainMismatch key=" << path.first->key << '\n';
                    continue;
                }
            } else {
                one = verifyMove(*current, *path.first, options, checker, moveDeadline, summary, metrics, log);
                if (!one) continue;
                if (chosen.cachedChild && chosen.cachedMove == path.first) {
                    child = std::move(chosen.cachedChild);
                    child->setCachedAiger(std::move(one->aigerBytes));
                } else {
                    const auto rebuildOneStart = Clock::now();
                    child = std::make_unique<Revision>(
                        std::move(one->circuit), options.cacheDominatorProjections, aigMode, std::move(one->aigerBytes),
                        options.enableSimFilter, static_cast<std::uint64_t>(options.seed) + revisionId + 1,
                        std::move(one->topo), options.enableSimFilter ? &cexBank : nullptr);
                    const double r1 = elapsed(rebuildOneStart);
                    metrics.revisionRebuild += r1;
                    ++metrics.revisionRebuilds;
                    metrics.commitRebuild += r1;
                    ++metrics.commitRebuilds;
                    metrics.simBuild += child->simBuildSeconds;
                }
            }
            auto touched = one->touched;
            std::optional<VerifiedMove> two;
            if (path.second) {
                two = verifyMove(*child, *path.second, options, checker, moveDeadline, summary, metrics, log);
                if (!two) continue;
                touched.insert(touched.end(), two->touched.begin(), two->touched.end());
                const auto rebuildTwoStart = Clock::now();
                child = std::make_unique<Revision>(
                    std::move(two->circuit), options.cacheDominatorProjections, aigMode, std::move(two->aigerBytes),
                    options.enableSimFilter, static_cast<std::uint64_t>(options.seed) + revisionId + 2,
                    std::move(two->topo));
                const double r2 = elapsed(rebuildTwoStart);
                metrics.revisionRebuild += r2;
                ++metrics.revisionRebuilds;
                metrics.commitRebuild += r2;
                ++metrics.commitRebuilds;
                metrics.simBuild += child->simBuildSeconds;
            }
            const auto count = child->gateCount();
            if (current->gateCount() - count != path.gain) {
                log << "status=GainMismatch path=" << path.first->key << '\n';
                continue;
            }
            if (options.backtrackDepth > 0 && (branchStack.empty() || commitsSinceBranchSave >= 15)) {
                std::vector<SavedPath> runners;
                std::set<std::pair<std::string, std::string>> seenRunners;
                seenRunners.emplace(path.first->key, path.second ? path.second->key : std::string{});
                for (std::size_t j = pathIdx + 1; j < paths.size() && runners.size() < 2; ++j) {
                    if (paths[j].gain <= 0) continue;
                    if (paths[j].first->key == path.first->key) continue;
                    const std::string secKey = paths[j].second ? paths[j].second->key : std::string{};
                    if (!seenRunners.emplace(paths[j].first->key, secKey).second) continue;
                    if (triedBacktrackPaths.count({revisionId, paths[j].first->key, secKey}) != 0) continue;
                    runners.push_back({*paths[j].first, paths[j].second, paths[j].gain});
                }
                if (runners.empty() && commitsSinceBranchSave >= 30) {
                    for (const auto& mv : first.moves) {
                        if (runners.size() >= 2) break;
                        if (mv.gain != 0 || mv.addedGates != 0) continue;
                        if (mv.key == path.first->key) continue;
                        if (!seenRunners.emplace(mv.key, std::string{}).second) continue;
                        if (triedBacktrackPaths.count({revisionId, mv.key, std::string{}}) != 0) continue;
                        runners.push_back({mv, std::nullopt, mv.gain});
                    }
                }
                if (!runners.empty()) {
                    if (branchStack.size() >= options.backtrackDepth) branchStack.pop_front();
                    branchStack.push_back(BranchPoint{current->circuit().clone(), revisionId, summary.rounds,
                                                      current->gateCount(), std::move(runners), options.seed});
                    commitsSinceBranchSave = 0;
                }
            }
            const auto recordMoveStats = [&]() {
                if (!options.dumpHotspotsPath.empty()) {
                    const auto tgate = attachment(path.first->alternative).target.wire.destination;
                    if (tgate < current->circuit().nodes().size()) {
                        const auto tv = current->circuit().nodes()[tgate].aagVar;
                        if (tv != 0) {
                            if (path.first->gain > 0) ++hotspotPosHits[tv];
                            else if (path.first->gain == 0) ++hotspotZeroHits[tv];
                        }
                    }
                }
                metrics.zeroGainCommitted += path.first->gain == 0;
                metrics.negGainCommitted += path.first->gain < 0;
                metrics.directRedundancyCommitted += path.first->directRemoval;
                metrics.zeroWrapperCommitted += (path.first->addedGates == 0);
                metrics.sa1Committed += (attachment(path.first->alternative).dominatorStuckAt == analysis::StuckAt::One);
                metrics.commitStrashHits += (path.first->strashHits > 0);
                metrics.commitAssocStrashHits += (path.first->assocStrashHits > 0);
                metrics.pairCommitted +=
                    (std::holds_alternative<GateAlternative>(path.first->alternative) &&
                     attachment(path.first->alternative).evidence == "Pair-Probe");
                if (path.second) {
                    metrics.directRedundancyCommitted += path.second->directRemoval;
                    metrics.zeroWrapperCommitted += (path.second->addedGates == 0);
                    metrics.sa1Committed +=
                        (attachment(path.second->alternative).dominatorStuckAt == analysis::StuckAt::One);
                    metrics.commitStrashHits += (path.second->strashHits > 0);
                    metrics.commitAssocStrashHits += (path.second->assocStrashHits > 0);
                    metrics.pairCommitted +=
                        (std::holds_alternative<GateAlternative>(path.second->alternative) &&
                         attachment(path.second->alternative).evidence == "Pair-Probe");
                }
            };
            if (options.checkpointEveryCommits == 1) {
                const bool beatCertified = static_cast<std::size_t>(count) < bestCertifiedGates;
                if (beatCertified) {
                    const auto outcome = checkpoint(original, originalAiger, child->circuit(), count, output, aigMode,
                                                    checker, currentCkptTimeout(), verifyUntil, started, summary,
                                                    metrics, lastCkptStats, log);
                    if (outcome != CheckpointOutcome::Published) {
                        continue;
                    }
                    bestCertifiedGates = static_cast<std::size_t>(count);
                    lastCertifiedCircuit = child->circuit().clone();
                    lastCertifiedCommits = inMemoryCommits + steps;
                    summary.gatesAfter = bestCertifiedGates;
                    summary.commits = inMemoryCommits + steps;
                    summary.status = "CertifiedImprovement";
                }
                trace << formatTraceMove(*path.first, *one, summary.rounds, 1, path.gain, policy,
                                         options.checkpointOnlyCec);
                if (two) {
                    trace << formatTraceMove(*path.second, *two, summary.rounds, 2, path.gain, policy,
                                             options.checkpointOnlyCec);
                }
                trace.flush();
                recordMoveStats();
                const auto updateStart = Clock::now();
                queue.refresh(*current, *child, touched);
                metrics.scheduling += elapsed(updateStart);
                current = std::move(child);
                ++revisionId;
                inMemoryCommits += steps;
                passCommits += steps;
                commitsSinceBranchSave += steps;
                commitsSinceCheckpoint = 0;
                lastCheckpointAt = Clock::now();
                if (static_cast<std::size_t>(count) < bestSeenGates) {
                    if (metrics.backtracks > 0 && beatCertified) {
                        ++metrics.postBacktrackImprovements;
                        if (!currentBacktrackWon) {
                            currentBacktrackWon = true;
                            ++metrics.backtrackWins;
                        }
                    }
                    bestSeenGates = static_cast<std::size_t>(count);
                    lastBestImprovementAt = Clock::now();
                }
                accepted = true;
                break;
            }
            pendingTrace.push_back(
                formatTraceMove(*path.first, *one, summary.rounds, 1, path.gain, policy, options.checkpointOnlyCec));
            if (two) {
                pendingTrace.push_back(formatTraceMove(*path.second, *two, summary.rounds, 2, path.gain, policy,
                                                       options.checkpointOnlyCec));
            }
            recordMoveStats();
            const auto updateStart = Clock::now();
            queue.refresh(*current, *child, touched);
            metrics.scheduling += elapsed(updateStart);
            current = std::move(child);
            ++revisionId;
            inMemoryCommits += steps;
            passCommits += steps;
            commitsSinceBranchSave += steps;
            commitsSinceCheckpoint += steps;
            if (static_cast<std::size_t>(count) < bestSeenGates) {
                if (metrics.backtracks > 0 && static_cast<std::size_t>(count) < bestCertifiedGates) {
                    ++metrics.postBacktrackImprovements;
                    if (!currentBacktrackWon) {
                        currentBacktrackWon = true;
                        ++metrics.backtrackWins;
                    }
                }
                bestSeenGates = static_cast<std::size_t>(count);
                lastBestImprovementAt = Clock::now();
            }
            accepted = true;
            const bool strictlyBetter = static_cast<std::size_t>(count) < bestCertifiedGates;
            const bool countDue = commitsSinceCheckpoint >= options.checkpointEveryCommits;
            const bool intervalDue =
                options.checkpointIntervalSeconds > 0.0 && elapsed(lastCheckpointAt) >= options.checkpointIntervalSeconds;
            const bool capReached = options.maxCommits != 0 && inMemoryCommits >= options.maxCommits;
            if (strictlyBetter && (countDue || intervalDue || capReached)) {
                const auto outcome = publishCurrentCheckpoint();
                if (outcome == CheckpointOutcome::HardFailure) {
                    if (options.checkpointOnlyCec) {
                        rollbackToLastCertified("PeriodicHardFailure");
                    } else {
                        periodicHardFailure = true;
                        log << "status=PeriodicCheckpointHardFailure certified_gates=" << summary.gatesAfter
                            << " uncheckpointed_commits=" << commitsSinceCheckpoint << '\n';
                    }
                } else if (outcome == CheckpointOutcome::TransientFailure) {
                    lastCheckpointAt = Clock::now();
                    log << "status=PeriodicCheckpointRetry certified_gates=" << summary.gatesAfter
                        << " uncheckpointed_commits=" << commitsSinceCheckpoint << '\n';
                }
            }
            break;
        }
        if (accepted) {
            consecutiveEmptyRounds = 0;
            ++consecutiveCommits;
            if (options.adaptiveBatch) {
                currentBatch1 = consecutiveCommits >= 3 ? std::max<std::size_t>(12, options.batch1 / 2) : options.batch1;
            }
        } else {
            consecutiveCommits = 0;
            ++consecutiveEmptyRounds;
            if (options.adaptiveBatch) {
                if (consecutiveEmptyRounds >= 12) {
                    currentBatch1 = std::min<std::size_t>(120, options.batch1 * 4);
                } else if (consecutiveEmptyRounds >= 4) {
                    currentBatch1 = std::min<std::size_t>(120, std::max(currentBatch1, options.batch1 * 2));
                }
            }
        }
        log << "round=" << summary.rounds << " pins=" << first.consumed << '/' << pins.size()
            << " paths=" << paths.size() << " committed=" << accepted << " gates=" << current->gateCount()
            << " certified_gates=" << summary.gatesAfter << " elapsed_s=" << elapsed(started) << '\n';
        if (candidates) candidates->flush();
    }
    if (commitsSinceCheckpoint > 0 && !periodicHardFailure &&
        static_cast<std::size_t>(current->gateCount()) < bestCertifiedGates) {
        const auto outcome = publishCurrentCheckpoint();
        if (outcome != CheckpointOutcome::Published) {
            log << "status=FinalCheckpointSkipped certified_gates=" << summary.gatesAfter
                << " uncheckpointed_commits=" << commitsSinceCheckpoint << '\n';
        }
    }
    log << "profile queries=" << metrics.queries << " wire_previews=" << metrics.wire << " gate_previews=" << metrics.gate
        << " schedule_s=" << metrics.scheduling << " search_s=" << metrics.search << " preview_s=" << metrics.preview
        << " lookahead_s=" << metrics.lookahead << " revision_rebuild_s=" << metrics.revisionRebuild
        << " revision_rebuilds=" << metrics.revisionRebuilds << " cec_s=" << metrics.cec
        << " move_cec_s=" << metrics.moveCec << " checkpoint_cec_s=" << metrics.checkpointCec
        << " aiger_write_s=" << metrics.aigerWrite << " abc_run_s=" << metrics.abcRun
        << " serialize_s=" << metrics.serialize << " checkpoint_s=" << metrics.checkpoint
        << " projection_s=" << metrics.projection << " setup_s=" << metrics.setup
        << " projection_builds=" << metrics.projectionBuilds << " projection_cache_hits=" << metrics.projectionCacheHits
        << " single_affected_nary=" << metrics.singleAffectedNary
        << " single_affected_unary=" << metrics.singleAffectedUnary
        << " multi_affected_gates=" << metrics.multiAffectedGates
        << " multi_affected_xor=" << metrics.multiAffectedXor
        << " projection_skipped=" << metrics.projectionSkipped
        << " shallow_s=" << metrics.shallow << " deep_s=" << metrics.tiers[0].deepSeconds + metrics.tiers[1].deepSeconds
        << " shallow_trials=" << metrics.shallowTrials << " deep_trials=" << metrics.deepTrials
        << " shallow_cutoffs=" << metrics.shallowCutoffs << " promoted_roots=" << metrics.deepRoots
        << " opportunities=" << metrics.tiers[0].opportunities + metrics.tiers[1].opportunities
        << " promoted=" << metrics.tiers[0].promoted + metrics.tiers[1].promoted
        << " improved=" << metrics.tiers[0].improved + metrics.tiers[1].improved
        << " zero_gain_reserved=" << metrics.zeroGainReserved << " zero_gain_committed=" << metrics.zeroGainCommitted
        << " zero_gain_positive_paths=" << metrics.zeroGainPositivePaths
        << " neg_gain_explored=" << metrics.negGainExplored << " neg_gain_committed=" << metrics.negGainCommitted
        << " neg_gain_positive_paths=" << metrics.negGainPositivePaths
        << " direct_red_found=" << metrics.directRedundancyFound
        << " direct_red_committed=" << metrics.directRedundancyCommitted
        << " zero_wrapper_committed=" << metrics.zeroWrapperCommitted
        << " sa1_committed=" << metrics.sa1Committed
        << " backtracks=" << metrics.backtracks << " backtrack_wins=" << metrics.backtrackWins
        << " post_backtrack_improvements=" << metrics.postBacktrackImprovements
        << " checkpoint_only_cec=" << (options.checkpointOnlyCec ? 1 : 0)
        << " checkpoint_rollbacks=" << metrics.checkpointRollbacks
        << " lookahead_children=" << metrics.lookaheadChildren
        << " lookahead_truncated=" << metrics.lookaheadTruncated
        << " passes=" << passNumber
        << " uncheckpointed_commits=" << commitsSinceCheckpoint
        << " elapsed_s=" << elapsed(started) << '\n';
    const double totalWall = std::max(1e-9, elapsed(started));
    const auto pctOf = [&](double s) { return 100.0 * s / totalWall; };
    const auto usPer = [](double s, std::size_t n) { return n > 0 ? (s * 1e6 / static_cast<double>(n)) : 0.0; };
    const double hop1SearchS = std::max(0.0, metrics.search - metrics.lookaheadSearch);
    const double deepS = metrics.tiers[0].deepSeconds + metrics.tiers[1].deepSeconds;
    const double wireOtherS = std::max(0.0, metrics.search - metrics.setup - metrics.projection - metrics.shallow - deepS);
    log << std::fixed << std::setprecision(2)
        << "timing_breakdown mode=" << (aigMode ? "aig" : "bench")
        << " threads=" << effectiveThreads
        << " total_s=" << totalWall
        << " hop1_search_s=" << hop1SearchS << "(" << pctOf(hop1SearchS) << "%)"
        << " lookahead_total_s=" << metrics.lookahead << "(" << pctOf(metrics.lookahead) << "%)"
        << " lookahead_rebuild_s=" << metrics.lookaheadRebuild << "(" << pctOf(metrics.lookaheadRebuild)
        << "%,n=" << metrics.lookaheadRebuilds << ",us=" << usPer(metrics.lookaheadRebuild, metrics.lookaheadRebuilds)
        << ")"
        << " lookahead_search_s=" << metrics.lookaheadSearch << "(" << pctOf(metrics.lookaheadSearch) << "%)"
        << " lookahead_skipped_empty=" << metrics.lookaheadSkippedEmpty
        << " lookahead_skipped_low_yield=" << metrics.lookaheadSkippedLowYield
        << " commit_rebuild_s=" << metrics.commitRebuild << "(" << pctOf(metrics.commitRebuild)
        << "%,n=" << metrics.commitRebuilds << ",us=" << usPer(metrics.commitRebuild, metrics.commitRebuilds) << ")"
        << " sim_build_s=" << metrics.simBuild << "(" << pctOf(metrics.simBuild) << "%)"
        << " sim_filtered=" << metrics.simFiltered
        << " materialize_s=" << metrics.materialize << "(" << pctOf(metrics.materialize) << "%)"
        << " setup_s=" << metrics.setup << "(" << pctOf(metrics.setup) << "%,us/q=" << usPer(metrics.setup, metrics.queries) << ")"
        << " projection_s=" << metrics.projection << "(" << pctOf(metrics.projection) << "%)"
        << " shallow_s=" << metrics.shallow << "(" << pctOf(metrics.shallow) << "%)"
        << " deep_s=" << deepS << "(" << pctOf(deepS) << "%)"
        << " wire_and_ma_s=" << wireOtherS << "(" << pctOf(wireOtherS) << "%,us/q=" << usPer(wireOtherS, metrics.queries) << ")"
        << " preview_s=" << metrics.preview << "(" << pctOf(metrics.preview)
        << "%,us=" << usPer(metrics.preview, metrics.wire + metrics.gate) << ")"
        << " cec_s=" << metrics.cec << "(" << pctOf(metrics.cec) << "%)"
        << " serialize_s=" << metrics.serialize << "(" << pctOf(metrics.serialize) << "%)"
        << " schedule_s=" << metrics.scheduling << "(" << pctOf(metrics.scheduling) << "%)"
        << " qps=" << (static_cast<double>(metrics.queries) / totalWall) << '\n';
    log << "gain_histogram preview_pos=" << metrics.previewPosGain
        << " preview_zero=" << metrics.previewZeroGain
        << " preview_neg=" << metrics.previewNegGain
        << " preview_strash_hits=" << metrics.previewStrashHits
        << " preview_assoc_strash_hits=" << metrics.previewAssocStrashHits
        << " preview_cycle_rejected=" << metrics.previewCycleRejected
        << " commit_strash_hits=" << metrics.commitStrashHits
        << " commit_assoc_strash_hits=" << metrics.commitAssocStrashHits
        << " direct_red_found=" << metrics.directRedundancyFound
        << " direct_red_committed=" << metrics.directRedundancyCommitted
        << " pair_probes=" << metrics.pairProbes
        << " pair_found=" << metrics.pairFound
        << " pair_committed=" << metrics.pairCommitted
        << " pair_strash_hits=" << metrics.pairStrashHits
        << " zero_pair_kept=" << metrics.zeroPairKept
        << " lookahead_stall_skipped=" << metrics.lookaheadStallSkipped
        << " cex_harvested=" << metrics.cexHarvested
        << " batch_rounds=" << metrics.batchRounds
        << " batch_extra_commits=" << metrics.batchExtraCommits << '\n';
    if (!options.dumpHotspotsPath.empty() && aigMode) {
        dumpAigHotspots(output, options.dumpHotspotsPath, hotspotZeroHits, hotspotPosHits);
    }
    return summary;
}

}  // namespace

OptimizeSummary optimizeCircuit(aig::Circuit circuit, const OptimizeOptions& options, std::ostream& log,
                                const std::string& outputPath) {
    return optimize(std::move(circuit), options, log, outputPath, Clock::now());
}

int runOptimizeCommand(int argc, char** argv) {
    OptimizeOptions options;
    std::string input;
    std::string output;
    bool explicitAlternatives = false;
    bool explicitDirectRedundancy = false;
    bool explicitAbsorbDominator = false;
    bool explicitDualPolarity = false;
    bool explicitStructuralTieBreak = false;
    bool explicitThreads = false;
    bool explicitFilterZero = false;
    bool explicitBatch1 = false;
    for (int index = 2; index < argc; ++index) {
        const std::string flag = argv[index];
        const auto need = [&] {
            if (index + 1 >= argc) throw std::invalid_argument("missing value for " + flag);
            return std::string(argv[++index]);
        };
        if (flag == "--input") input = need();
        else if (flag == "--output") output = need();
        else if (flag == "--format") {
            const auto value = need();
            if (value == "auto") options.format = OptimizeOptions::Format::Auto;
            else if (value == "bench") options.format = OptimizeOptions::Format::Bench;
            else if (value == "aag") options.format = OptimizeOptions::Format::Aag;
            else throw std::invalid_argument("format must be auto, bench, or aag");
        } else if (flag == "--alternatives") {
            explicitAlternatives = true;
            const auto value = need();
            if (value == "wire") options.alternatives = OptimizeOptions::Alternatives::Wire;
            else if (value == "gate") options.alternatives = OptimizeOptions::Alternatives::Gate;
            else if (value == "both") options.alternatives = OptimizeOptions::Alternatives::Both;
            else throw std::invalid_argument("alternatives must be wire, gate, or both");
        } else if (flag == "--policy") {
            const auto value = need();
            if (value == "greedy") options.policy = OptimizeOptions::Policy::Greedy;
            else if (value == "lookahead2") options.policy = OptimizeOptions::Policy::Lookahead2;
            else throw std::invalid_argument("policy must be greedy or lookahead2");
        } else if (flag == "--gate-search") {
            const auto value = need();
            if (value == "full") options.gateSearch = OptimizeOptions::GateSearch::Full;
            else if (value == "tiered") options.gateSearch = OptimizeOptions::GateSearch::Tiered;
            else if (value == "shallow-only") options.gateSearch = OptimizeOptions::GateSearch::ShallowOnly;
            else throw std::invalid_argument("gate search must be full, tiered, or shallow-only");
        } else if (flag == "--rank-alternatives") {
            options.rankAlternatives = true;
        } else if (flag == "--no-projection-cache") options.cacheDominatorProjections = false;
        else if (flag == "--no-zero-lookahead") options.reserveZeroGainLookahead = false;
        else if (flag == "--adaptive-zero-lookahead") options.adaptiveZeroGainLookahead = true;
        else if (flag == "--causal-zero-lookahead") options.causalZeroLookahead = true;
        else if (flag == "--negative-lookahead-floor") options.negativeLookaheadFloor = std::stoi(need());
        else if (flag == "--direct-redundancy") {
            explicitDirectRedundancy = true;
            options.directRedundancy = true;
        } else if (flag == "--no-direct-redundancy") {
            explicitDirectRedundancy = true;
            options.directRedundancy = false;
        } else if (flag == "--absorb-dominator") {
            explicitAbsorbDominator = true;
            options.absorbDominator = true;
        } else if (flag == "--dual-dominator-polarity") {
            explicitDualPolarity = true;
            options.dualDominatorPolarity = true;
        } else if (flag == "--adaptive-batch") options.adaptiveBatch = true;
        else if (flag == "--structural-tie-break") {
            explicitStructuralTieBreak = true;
            options.structuralTieBreak = true;
        } else if (flag == "--late-deep-search") options.lateDeepSearch = true;
        else if (flag == "--backtrack-depth") options.backtrackDepth = std::stoull(need());
        else if (flag == "--backtrack-stall-rounds") options.backtrackStallRounds = std::stoull(need());
        else if (flag == "--max-backtracks") options.maxBacktracks = std::stoull(need());
        else if (flag == "--stall-seconds") options.stallSeconds = std::stod(need());
        else if (flag == "--equal-lookahead-share") options.equalLookaheadShare = true;
        else if (flag == "--round-budget-seconds") options.roundBudgetSeconds = std::stod(need());
        else if (flag == "--limit-seconds") options.limitSeconds = std::stod(need());
        else if (flag == "--batch1") {
            explicitBatch1 = true;
            options.batch1 = std::stoull(need());
        } else if (flag == "--threads") {
            explicitThreads = true;
            options.threads = std::stoull(need());
        } else if (flag == "--no-sim-filter") {
            options.enableSimFilter = false;
        } else if (flag == "--filter-zero-lookahead") {
            explicitFilterZero = true;
            options.filterLowYieldZeroLookahead = true;
        } else if (flag == "--no-filter-zero-lookahead") {
            explicitFilterZero = true;
            options.filterLowYieldZeroLookahead = false;
        } else if (flag == "--greedy-on-positive") {
            options.greedyOnPositive = true;
        } else if (flag == "--max-pair-probes") {
            options.maxPairProbes = std::stoull(need());
        } else if (flag == "--tiered-pair-probes") {
            options.tieredPairProbes = true;
        } else if (flag == "--lookahead-stall-rounds") {
            options.lookaheadStallRounds = std::stoull(need());
        } else if (flag == "--max-batch-commit") {
            options.maxBatchCommit = std::max<std::size_t>(1, std::stoull(need()));
        } else if (flag == "--dump-hotspots") {
            options.dumpHotspotsPath = need();
        } else if (flag == "--max-commits" || flag == "--defer-rounds") options.maxCommits = std::stoull(need());
        else if (flag == "--checkpoint-every") options.checkpointEveryCommits = std::stoull(need());
        else if (flag == "--checkpoint-interval-seconds") options.checkpointIntervalSeconds = std::stod(need());
        else if (flag == "--checkpoint-only-cec") options.checkpointOnlyCec = true;
        else if (flag == "--step-cec") options.checkpointOnlyCec = false;
        else if (flag == "--multi-pass") options.multiPass = true;
        else if (flag == "--compact-logs") options.compactLogs = true;
        else if (flag == "--batch2") options.batch2 = std::stoull(need());
        else if (flag == "--width") options.width = std::stoull(need());
        else if (flag == "--cec-shortlist") options.cecShortlist = std::stoull(need());
        else if (flag == "--seed") options.seed = static_cast<std::uint32_t>(std::stoul(need()));
        else throw std::invalid_argument("unknown option " + flag);
    }
    if (input.empty()) throw std::invalid_argument("rar_optimize requires --input");
    const auto endsWithCi = [](const std::string& s, const std::string& suffix) {
        if (s.size() < suffix.size()) return false;
        for (std::size_t i = 0; i < suffix.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) !=
                std::tolower(static_cast<unsigned char>(suffix[i]))) {
                return false;
            }
        }
        return true;
    };
    const bool useAag =
        options.format == OptimizeOptions::Format::Aag ||
        (options.format == OptimizeOptions::Format::Auto && endsWithCi(input, ".aag"));
    if (output.empty()) {
        output = useAag ? "optimized.aag" : "optimized.bench";
    }
    if (std::filesystem::exists(output) && std::filesystem::equivalent(input, output)) {
        throw std::invalid_argument("optimizer output must differ from its input circuit");
    }
    if (useAag) {
        options.format = OptimizeOptions::Format::Aag;
        if (!explicitDirectRedundancy) options.directRedundancy = true;
        if (!explicitAbsorbDominator) options.absorbDominator = false;
        if (!explicitAlternatives) options.alternatives = OptimizeOptions::Alternatives::Wire;
        if (!explicitDualPolarity) options.dualDominatorPolarity = true;
        if (!explicitStructuralTieBreak) options.structuralTieBreak = true;
        if (!explicitThreads) options.threads = 0;  // auto up to 8 cores
        if (!explicitFilterZero) options.filterLowYieldZeroLookahead = true;
        if (!explicitBatch1) options.batch1 = 64;
    }
    const auto started = Clock::now();
    auto circuit = useAag ? aig::AagParser::parseFile(input) : aig::BenchParser::parseFile(input);
    const auto summary = optimize(std::move(circuit), options, std::cerr, output, started);
    std::cout << "rar_optimize status=" << summary.status << " gates_before=" << summary.gatesBefore
              << " gates_after=" << summary.gatesAfter << " commits=" << summary.commits
              << " rounds=" << summary.rounds << " cec_pairs=" << summary.cecCalls << '\n';
    return summary.status == "NoCertifiedResult" ? 1 : 0;
}

}  // namespace satrar::rar
