#pragma once

#include "satrar/aig/Circuit.hpp"
#include "satrar/rar/Alternative.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace satrar::rar {

/// Read-only indices shared by all candidate patches of one pure 2-input AIG revision.
class AigRewriteIndex {
public:
    explicit AigRewriteIndex(const aig::Circuit& circuit);
    AigRewriteIndex(const aig::Circuit& circuit, const std::vector<aig::NodeId>& topo);

    [[nodiscard]] const aig::Circuit& circuit() const noexcept { return circuit_; }
    [[nodiscard]] int andCount() const noexcept { return andCount_; }
    [[nodiscard]] int gateCount() const noexcept { return andCount_; }
    [[nodiscard]] int references(aig::NodeId id) const { return refs_.at(id); }
    [[nodiscard]] bool live(aig::NodeId id) const { return live_.at(id); }
    [[nodiscard]] int level(aig::NodeId id) const { return level_.at(id); }
    [[nodiscard]] int maxLevel() const noexcept { return maxLevel_; }
    /// Lazy node name formatting (avoids allocating O(N) heap strings per revision).
    [[nodiscard]] std::string name(aig::NodeId id) const;

    [[nodiscard]] const std::unordered_map<std::uint64_t, aig::NodeId>& strashMap() const noexcept { return strash_; }

    [[nodiscard]] static std::uint64_t packKey(aig::Literal a, aig::Literal b) noexcept {
        std::uint32_t x = a.raw();
        std::uint32_t y = b.raw();
        if (x > y) {
            std::swap(x, y);
        }
        return (static_cast<std::uint64_t>(x) << 32u) | static_cast<std::uint64_t>(y);
    }

private:
    friend class AigRewrite;
    const aig::Circuit& circuit_;
    std::vector<int> refs_;
    std::vector<std::vector<aig::NodeId>> fanouts_;
    std::vector<std::vector<std::size_t>> outputUsers_;
    std::vector<bool> live_;
    std::vector<int> level_;
    std::unordered_map<std::uint64_t, aig::NodeId> strash_;
    std::uint32_t maxVar_ = 0;
    int andCount_ = 0;
    int maxLevel_ = 0;
};

/// Sparse 2-input AIG overlay with online structural hashing, O(1) associative strash probing,
/// exact fanout maintenance, cycle rejection, and cascading collapse.
class AigRewrite {
public:
    explicit AigRewrite(const AigRewriteIndex& index);

    void add(const Alternative& alternative);
    void remove(analysis::PinFault target);

    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] bool cycleRejected() const noexcept { return cycleRejected_; }
    [[nodiscard]] int andCount() const noexcept { return andCount_; }
    [[nodiscard]] int gateCount() const noexcept { return andCount_; }
    [[nodiscard]] std::size_t addedAndCount() const noexcept { return addedCount_; }
    [[nodiscard]] std::size_t strashHits() const noexcept { return strashHits_; }
    [[nodiscard]] std::size_t associativeStrashHits() const noexcept { return assocStrashHits_; }
    [[nodiscard]] aig::Circuit materialize() const;
    [[nodiscard]] std::pair<aig::Circuit, std::vector<aig::NodeId>> materializeWithTopo() const;
    [[nodiscard]] std::vector<std::uint32_t> affectedVariables() const;
    [[nodiscard]] std::vector<std::uint32_t> triggerVariables() const;
    [[nodiscard]] std::vector<std::string> removedGates() const;
    [[nodiscard]] std::size_t newlySingleUseGates() const;
    [[nodiscard]] int maxUnlockedMffc(int cap = 16) const;

private:
    using Pair = std::pair<aig::Literal, aig::Literal>;

    [[nodiscard]] aig::NodeId driver(aig::Literal literal) const;
    [[nodiscard]] std::uint32_t variable(aig::NodeId id) const;
    [[nodiscard]] bool isAndNode(aig::NodeId id) const;
    [[nodiscard]] bool isAlive(aig::NodeId id) const;
    [[nodiscard]] Pair inputsOf(aig::NodeId id) const;
    [[nodiscard]] int refCount(aig::NodeId id) const;
    [[nodiscard]] aig::Literal output(std::size_t port) const;
    [[nodiscard]] const std::vector<aig::NodeId>& fanoutsOf(aig::NodeId id) const;
    [[nodiscard]] std::vector<aig::NodeId>& mutableFanouts(aig::NodeId id);
    [[nodiscard]] std::vector<std::size_t>& mutableOutputUsers(aig::NodeId id);

    [[nodiscard]] aig::NodeId lookupStrash(aig::Literal a, aig::Literal b) const;
    void unregisterStrash(aig::NodeId id, Pair pair);
    void registerStrash(aig::NodeId id, Pair pair);

    [[nodiscard]] bool wouldCreateCycle(aig::NodeId source, aig::NodeId target, aig::NodeId excludedConsumer) const;

    void addFanout(aig::NodeId src, aig::NodeId dst);
    void removeFanout(aig::NodeId src, aig::NodeId dst);
    void adjustRef(aig::Literal lit, int delta);
    void enqueue(aig::NodeId id);
    void drop(aig::NodeId id);
    void replaceUses(aig::NodeId source, aig::Literal replacement, aig::NodeId excludedConsumer = aig::kInvalidNodeId);
    [[nodiscard]] aig::Literal appendAnd(aig::Literal a, aig::Literal b, bool* hitStrash = nullptr,
                                         aig::NodeId forbiddenStrash = aig::kInvalidNodeId);
    void updateInputs(aig::NodeId id, aig::Literal a, aig::Literal b);
    void fold(aig::NodeId id);
    void drainPending();

    const AigRewriteIndex& index_;
    std::unordered_map<aig::NodeId, Pair> changed_;
    std::unordered_map<aig::NodeId, std::uint32_t> addedVars_;
    std::unordered_map<std::uint32_t, aig::NodeId> addedVarToNode_;
    std::unordered_set<aig::NodeId> removed_;
    std::unordered_map<aig::NodeId, int> refs_;
    std::unordered_map<aig::NodeId, std::vector<aig::NodeId>> fanouts_;
    std::unordered_map<aig::NodeId, std::vector<std::size_t>> outputUsers_;
    std::unordered_map<std::size_t, aig::Literal> outputs_;
    std::unordered_map<std::uint64_t, aig::NodeId> strashOverride_;
    std::vector<aig::NodeId> pending_;
    std::unordered_set<aig::NodeId> queued_;
    aig::NodeId nextNodeId_ = 0;
    std::uint32_t nextVar_ = 0;
    int andCount_ = 0;
    std::size_t addedCount_ = 0;
    std::size_t strashHits_ = 0;
    std::size_t assocStrashHits_ = 0;
    bool valid_ = true;
    bool cycleRejected_ = false;
};

}  // namespace satrar::rar
