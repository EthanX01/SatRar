// Zero-dependency C++17 sequential-safe AIG Window LNS & Structural Fingerprint tool.
// Subcommands:
//   fingerprint <a.aag> [b.aag ...]         -- Node-ID-invariant recursive structural hashes & Jaccard distances
//   extract --input G.aag --out-dir DIR     -- Convex sequential-safe window extraction (topo|sat-guided)
//   stitch  --global G.aag --manifest M.json --opt-win W.aag --output OUT.aag
//                                           -- Acyclic window stitching + online strashing + latch preservation

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct LatchDef {
    std::uint32_t qLit = 0;      // even literal
    std::uint32_t nextLit = 0;   // arbitrary literal
    std::string initToken;       // optional 3rd token ("0", "1", or qLit)
};

struct AndDef {
    std::uint32_t lhs = 0;       // even literal >= 2
    std::uint32_t rhs0 = 0;
    std::uint32_t rhs1 = 0;
};

struct AagCircuit {
    std::uint32_t M = 0;
    std::uint32_t I = 0;
    std::uint32_t L = 0;
    std::uint32_t O = 0;
    std::uint32_t A = 0;
    std::vector<std::uint32_t> inputs;
    std::vector<LatchDef> latches;
    std::vector<std::uint32_t> outputs;
    std::vector<AndDef> ands;
    std::vector<std::string> trailingLines;  // symbols + comments
};

AagCircuit readAag(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open AAG file: " + path);
    std::string line;
    if (!std::getline(in, line)) throw std::runtime_error("empty AAG file: " + path);
    std::istringstream hs(line);
    std::string magic;
    AagCircuit c;
    if (!(hs >> magic >> c.M >> c.I >> c.L >> c.O >> c.A) || magic != "aag") {
        throw std::runtime_error("invalid AAG header in: " + path);
    }
    c.inputs.resize(c.I);
    for (std::uint32_t i = 0; i < c.I; ++i) {
        if (!std::getline(in, line)) throw std::runtime_error("truncated inputs in: " + path);
        std::istringstream ls(line);
        if (!(ls >> c.inputs[i])) throw std::runtime_error("bad input literal in: " + path);
    }
    c.latches.resize(c.L);
    for (std::uint32_t i = 0; i < c.L; ++i) {
        if (!std::getline(in, line)) throw std::runtime_error("truncated latches in: " + path);
        std::istringstream ls(line);
        if (!(ls >> c.latches[i].qLit >> c.latches[i].nextLit)) {
            throw std::runtime_error("bad latch line in: " + path);
        }
        std::string initTok;
        if (ls >> initTok) c.latches[i].initToken = initTok;
    }
    c.outputs.resize(c.O);
    for (std::uint32_t i = 0; i < c.O; ++i) {
        if (!std::getline(in, line)) throw std::runtime_error("truncated outputs in: " + path);
        std::istringstream ls(line);
        if (!(ls >> c.outputs[i])) throw std::runtime_error("bad output literal in: " + path);
    }
    c.ands.resize(c.A);
    for (std::uint32_t i = 0; i < c.A; ++i) {
        if (!std::getline(in, line)) throw std::runtime_error("truncated ANDs in: " + path);
        std::istringstream ls(line);
        if (!(ls >> c.ands[i].lhs >> c.ands[i].rhs0 >> c.ands[i].rhs1)) {
            throw std::runtime_error("bad AND line in: " + path);
        }
    }
    while (std::getline(in, line)) {
        c.trailingLines.push_back(line);
    }
    return c;
}

void writeAag(const std::string& path, const AagCircuit& c) {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("cannot write AAG file: " + path);
    out << "aag " << c.M << ' ' << c.I << ' ' << c.L << ' ' << c.O << ' ' << c.A << '\n';
    for (auto lit : c.inputs) out << lit << '\n';
    for (const auto& l : c.latches) {
        out << l.qLit << ' ' << l.nextLit;
        if (!l.initToken.empty()) out << ' ' << l.initToken;
        out << '\n';
    }
    for (auto lit : c.outputs) out << lit << '\n';
    for (const auto& a : c.ands) out << a.lhs << ' ' << a.rhs0 << ' ' << a.rhs1 << '\n';
    for (const auto& s : c.trailingLines) out << s << '\n';
}

inline std::uint64_t splitmix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

inline std::uint64_t combineAndHash(std::uint64_t h0, std::uint64_t h1) noexcept {
    if (h0 > h1) std::swap(h0, h1);
    return splitmix64(h0 ^ splitmix64(h1 + 0x517cc1b727220a95ULL));
}

inline std::uint64_t invertHash(std::uint64_t h, bool inv) noexcept {
    return inv ? splitmix64(h ^ 0xd6e8feb86659fd93ULL) : h;
}

struct GraphView {
    std::uint32_t maxVar = 0;
    std::vector<int> andIdx;               // var -> index in c.ands, -1 if not AND
    std::vector<std::uint8_t> isRootVar;   // PI or Latch Q
    std::vector<std::uint32_t> topoAnds;   // AND variables in strict topological order
    std::vector<std::uint32_t> topoPos;    // var -> position in topoAnds (UINT32_MAX if not AND)
    std::vector<std::uint32_t> level;      // combinational level (0 for const/PI/Latch)
    std::vector<std::uint32_t> fanoutCnt;  // total references (AND fanins + POs + Latch Ds)
    std::vector<std::vector<std::uint32_t>> fanouts;  // var -> consumer AND vars
};

GraphView buildGraphView(const AagCircuit& c) {
    GraphView g;
    g.maxVar = c.M;
    for (auto l : c.inputs) g.maxVar = std::max(g.maxVar, l >> 1);
    for (const auto& l : c.latches) {
        g.maxVar = std::max(g.maxVar, l.qLit >> 1);
        g.maxVar = std::max(g.maxVar, l.nextLit >> 1);
    }
    for (auto l : c.outputs) g.maxVar = std::max(g.maxVar, l >> 1);
    for (const auto& a : c.ands) {
        g.maxVar = std::max(g.maxVar, a.lhs >> 1);
        g.maxVar = std::max(g.maxVar, a.rhs0 >> 1);
        g.maxVar = std::max(g.maxVar, a.rhs1 >> 1);
    }
    const std::size_t nVars = static_cast<std::size_t>(g.maxVar) + 1;
    g.andIdx.assign(nVars, -1);
    g.isRootVar.assign(nVars, 0);
    g.topoPos.assign(nVars, std::numeric_limits<std::uint32_t>::max());
    g.level.assign(nVars, 0);
    g.fanoutCnt.assign(nVars, 0);
    g.fanouts.resize(nVars);

    g.isRootVar[0] = 1;
    for (auto lit : c.inputs) g.isRootVar[lit >> 1] = 1;
    for (const auto& l : c.latches) g.isRootVar[l.qLit >> 1] = 1;
    for (std::size_t i = 0; i < c.ands.size(); ++i) {
        const std::uint32_t v = c.ands[i].lhs >> 1;
        g.andIdx[v] = static_cast<int>(i);
    }

    // Build fanout adjacency and in-degree for topological sort of ANDs
    std::vector<std::uint32_t> indeg(nVars, 0);
    for (const auto& a : c.ands) {
        const std::uint32_t v = a.lhs >> 1;
        const std::uint32_t u0 = a.rhs0 >> 1;
        const std::uint32_t u1 = a.rhs1 >> 1;
        ++g.fanoutCnt[u0];
        ++g.fanoutCnt[u1];
        if (g.andIdx[u0] >= 0) {
            g.fanouts[u0].push_back(v);
            ++indeg[v];
        }
        if (g.andIdx[u1] >= 0) {
            g.fanouts[u1].push_back(v);
            ++indeg[v];
        }
    }
    for (auto lit : c.outputs) ++g.fanoutCnt[lit >> 1];
    for (const auto& l : c.latches) ++g.fanoutCnt[l.nextLit >> 1];

    // Kahn's topological sort (deterministic by ascending variable ID)
    std::queue<std::uint32_t> q;
    for (const auto& a : c.ands) {
        const std::uint32_t v = a.lhs >> 1;
        if (indeg[v] == 0) q.push(v);
    }
    g.topoAnds.reserve(c.ands.size());
    while (!q.empty()) {
        const std::uint32_t v = q.front();
        q.pop();
        g.topoPos[v] = static_cast<std::uint32_t>(g.topoAnds.size());
        g.topoAnds.push_back(v);
        const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[v])];
        g.level[v] = 1 + std::max(g.level[a.rhs0 >> 1], g.level[a.rhs1 >> 1]);
        for (std::uint32_t w : g.fanouts[v]) {
            if (--indeg[w] == 0) q.push(w);
        }
    }
    if (g.topoAnds.size() != c.ands.size()) {
        throw std::runtime_error("combinational cycle detected in AAG");
    }
    return g;
}

// ============================================================================
// Subcommand 1: fingerprint (Node-ID-invariant recursive structural hashing)
// ============================================================================
std::vector<std::uint64_t> computeStructuralFingerprint(const AagCircuit& c, std::size_t maxHashes = 4096) {
    const GraphView g = buildGraphView(c);
    const std::size_t nVars = static_cast<std::size_t>(g.maxVar) + 1;

    // 1. Recursive full-cone structural hash (Node-ID-invariant: rooted solely by PI/Latch ordinal!)
    std::vector<std::uint64_t> hFull(nVars, 0);
    hFull[0] = 0x243f6a8885a308d3ULL;
    for (std::uint32_t i = 0; i < c.inputs.size(); ++i) {
        hFull[c.inputs[i] >> 1] = splitmix64(0x100000000ULL + i);
    }
    for (std::uint32_t i = 0; i < c.latches.size(); ++i) {
        hFull[c.latches[i].qLit >> 1] = splitmix64(0x200000000ULL + i);
    }
    for (std::uint32_t v : g.topoAnds) {
        const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[v])];
        const std::uint64_t l0 = invertHash(hFull[a.rhs0 >> 1], (a.rhs0 & 1u) != 0);
        const std::uint64_t l1 = invertHash(hFull[a.rhs1 >> 1], (a.rhs1 & 1u) != 0);
        hFull[v] = combineAndHash(l0, l1);
    }

    // Collect deduplicated sorted hash set; use bottom-k min-hash sketch if > maxHashes
    // (Bottom-k min-hash is an unbiased, order-independent estimator of exact Jaccard similarity!)
    std::vector<std::uint64_t> hashes;
    hashes.reserve(g.topoAnds.size());
    for (std::uint32_t v : g.topoAnds) {
        hashes.push_back(hFull[v]);
    }
    std::sort(hashes.begin(), hashes.end());
    hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
    if (hashes.size() > maxHashes) {
        hashes.resize(maxHashes);
    }
    return hashes;
}

double jaccardDistance(const std::vector<std::uint64_t>& a, const std::vector<std::uint64_t>& b) {
    if (a.empty() && b.empty()) return 0.0;
    std::size_t i = 0, j = 0, inter = 0, uni = 0;
    while (i < a.size() && j < b.size()) {
        if (a[i] == b[j]) {
            ++inter;
            ++uni;
            ++i;
            ++j;
        } else if (a[i] < b[j]) {
            ++uni;
            ++i;
        } else {
            ++uni;
            ++j;
        }
    }
    uni += (a.size() - i) + (b.size() - j);
    if (uni == 0) return 0.0;
    return 1.0 - (static_cast<double>(inter) / static_cast<double>(uni));
}

int cmdFingerprint(int argc, char** argv) {
    std::size_t maxHashes = 4096;
    std::vector<std::string> files;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--sketch" && i + 1 < argc) {
            maxHashes = std::stoull(argv[++i]);
        } else {
            files.push_back(arg);
        }
    }
    if (files.empty()) throw std::invalid_argument("fingerprint requires at least one .aag file");

    std::vector<std::vector<std::uint64_t>> fps;
    std::vector<std::uint32_t> ands;
    std::vector<std::uint32_t> levs;
    for (const auto& f : files) {
        const AagCircuit c = readAag(f);
        const GraphView g = buildGraphView(c);
        std::uint32_t maxLev = 0;
        for (auto l : c.outputs) maxLev = std::max(maxLev, g.level[l >> 1]);
        for (const auto& l : c.latches) maxLev = std::max(maxLev, g.level[l.nextLit >> 1]);
        fps.push_back(computeStructuralFingerprint(c, maxHashes));
        ands.push_back(c.A);
        levs.push_back(maxLev);
    }

    // Emit clean JSON with pairwise Jaccard distances
    std::cout << "{\n  \"files\": [\n";
    for (std::size_t i = 0; i < files.size(); ++i) {
        std::cout << "    {\"path\": \"" << files[i] << "\", \"and\": " << ands[i]
                  << ", \"lev\": " << levs[i] << ", \"sketch_size\": " << fps[i].size() << "}"
                  << (i + 1 < files.size() ? "," : "") << "\n";
    }
    std::cout << "  ],\n  \"jaccard_distance\": [\n";
    std::cout << std::fixed << std::setprecision(6);
    for (std::size_t i = 0; i < files.size(); ++i) {
        std::cout << "    [";
        for (std::size_t j = 0; j < files.size(); ++j) {
            std::cout << (i == j ? 0.0 : jaccardDistance(fps[i], fps[j]))
                      << (j + 1 < files.size() ? ", " : "");
        }
        std::cout << "]" << (i + 1 < files.size() ? "," : "") << "\n";
    }
    std::cout << "  ]\n}\n";
    return 0;
}

// ============================================================================
// Subcommand 2: extract (Convex Sequential-Safe Window Extraction: topo | sat-guided)
// ============================================================================
struct HotspotRow {
    double mffc = 1.0;
    double reconv = 0.0;
    double zeroHits = 0.0;
    double posHits = 0.0;
    double combined = 0.0;
};

std::unordered_map<std::uint32_t, HotspotRow> readHotspots(const std::string& path) {
    std::unordered_map<std::uint32_t, HotspotRow> out;
    if (path.empty()) return out;
    std::ifstream in(path);
    if (!in) return out;
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::istringstream ss(line);
        std::uint32_t var = 0;
        double mffc = 1.0, fanout = 1.0, reconv = 0.0, zhits = 0.0, phits = 0.0;
        if (ss >> var >> mffc >> fanout >> reconv >> zhits >> phits) {
            HotspotRow r;
            r.mffc = mffc;
            r.reconv = reconv;
            r.zeroHits = zhits;
            r.posHits = phits;
            // Normalized priority weight combining MFFC, reconvergence, and SatRAR hits
            r.combined = 0.45 * std::log1p(mffc) + 0.30 * std::log1p(reconv) +
                         0.15 * std::log1p(zhits) + 0.35 * std::log1p(phits);
            out[var] = r;
        }
    }
    return out;
}

// Compute exact topological convex closure: fwd_reach(W) \cap bwd_reach(W)
// Guarantees 100% mathematically acyclic stitching for ANY combinational rewrite of W!
std::vector<std::uint32_t> convexClosure(const AagCircuit& c, const GraphView& g,
                                         const std::vector<std::uint32_t>& seedNodes) {
    const std::size_t nVars = static_cast<std::size_t>(g.maxVar) + 1;
    std::vector<std::uint8_t> inSeed(nVars, 0);
    std::uint32_t minPos = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t maxPos = 0;
    for (std::uint32_t v : seedNodes) {
        if (v < nVars && g.andIdx[v] >= 0) {
            inSeed[v] = 1;
            minPos = std::min(minPos, g.topoPos[v]);
            maxPos = std::max(maxPos, g.topoPos[v]);
        }
    }
    if (minPos > maxPos) return {};

    // Forward reachability from seedNodes (bounded by maxPos)
    std::vector<std::uint8_t> fwd(nVars, 0);
    for (std::uint32_t p = minPos; p <= maxPos; ++p) {
        const std::uint32_t v = g.topoAnds[p];
        if (inSeed[v]) {
            fwd[v] = 1;
        } else {
            const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[v])];
            if (fwd[a.rhs0 >> 1] || fwd[a.rhs1 >> 1]) fwd[v] = 1;
        }
    }
    // Backward reachability from seedNodes (bounded by minPos)
    std::vector<std::uint8_t> bwd(nVars, 0);
    for (std::size_t p = maxPos + 1; p-- > minPos;) {
        const std::uint32_t v = g.topoAnds[p];
        if (inSeed[v]) {
            bwd[v] = 1;
        } else {
            for (std::uint32_t w : g.fanouts[v]) {
                if (bwd[w]) {
                    bwd[v] = 1;
                    break;
                }
            }
        }
    }
    std::vector<std::uint32_t> closed;
    for (std::uint32_t p = minPos; p <= maxPos; ++p) {
        const std::uint32_t v = g.topoAnds[p];
        if (fwd[v] && bwd[v]) closed.push_back(v);
    }
    return closed;
}

struct ExtractedWindow {
    std::size_t index = 0;
    std::vector<std::uint32_t> nodes;     // global AND vars in topological order
    std::vector<std::uint32_t> wPiLits;   // external even literals (var << 1)
    std::vector<std::uint32_t> wPoVars;   // internal AND vars referenced externally
    double satScore = 0.0;
    double mffcSum = 0.0;
    double reconvSum = 0.0;
    double hitSum = 0.0;
    std::size_t boundaryCost = 0;
};

ExtractedWindow materializeWindow(const AagCircuit& c, const GraphView& g,
                                  const std::vector<std::uint32_t>& winNodes,
                                  const std::unordered_map<std::uint32_t, HotspotRow>& hotspots,
                                  std::size_t winIdx) {
    const std::size_t nVars = static_cast<std::size_t>(g.maxVar) + 1;
    std::vector<std::uint8_t> inWin(nVars, 0);
    for (std::uint32_t v : winNodes) inWin[v] = 1;

    // Sort window nodes strictly in topological order
    std::vector<std::uint32_t> ordered = winNodes;
    std::sort(ordered.begin(), ordered.end(), [&](std::uint32_t a, std::uint32_t b) {
        return g.topoPos[a] < g.topoPos[b];
    });
    ordered.erase(std::unique(ordered.begin(), ordered.end()), ordered.end());

    // Identify external W_PIs (by base variable, even literal)
    std::vector<std::uint8_t> isWpi(nVars, 0);
    std::vector<std::uint32_t> wPiVars;
    for (std::uint32_t v : ordered) {
        const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[v])];
        for (std::uint32_t rhs : {a.rhs0, a.rhs1}) {
            const std::uint32_t u = rhs >> 1;
            if (u != 0 && !inWin[u] && !isWpi[u]) {
                isWpi[u] = 1;
                wPiVars.push_back(u);
            }
        }
    }
    std::sort(wPiVars.begin(), wPiVars.end());

    // Identify W_POs (nodes inside W referenced by external ANDs, global POs, or Latch Ds)
    std::vector<std::uint8_t> isWpo(nVars, 0);
    for (auto lit : c.outputs) {
        const std::uint32_t v = lit >> 1;
        if (inWin[v]) isWpo[v] = 1;
    }
    for (const auto& l : c.latches) {
        const std::uint32_t v = l.nextLit >> 1;
        if (inWin[v]) isWpo[v] = 1;
    }
    for (std::uint32_t v : ordered) {
        if (isWpo[v]) continue;
        for (std::uint32_t w : g.fanouts[v]) {
            if (!inWin[w]) {
                isWpo[v] = 1;
                break;
            }
        }
    }
    std::vector<std::uint32_t> wPoVars;
    for (std::uint32_t v : ordered) {
        if (isWpo[v]) wPoVars.push_back(v);
    }

    ExtractedWindow ew;
    ew.index = winIdx;
    ew.nodes = std::move(ordered);
    ew.wPiLits.reserve(wPiVars.size());
    for (std::uint32_t u : wPiVars) ew.wPiLits.push_back(u << 1);
    ew.wPoVars = std::move(wPoVars);
    ew.boundaryCost = ew.wPiLits.size() + ew.wPoVars.size();

    for (std::uint32_t v : ew.nodes) {
        auto it = hotspots.find(v);
        if (it != hotspots.end()) {
            ew.mffcSum += it->second.mffc;
            ew.reconvSum += it->second.reconv;
            ew.hitSum += it->second.zeroHits + 2.0 * it->second.posHits;
        }
    }
    return ew;
}

void writeWindowArtifacts(const AagCircuit& c, const GraphView& g, const ExtractedWindow& ew,
                          const fs::path& outDir) {
    // Build pure combinational sub-AIG (L = 0)
    std::unordered_map<std::uint32_t, std::uint32_t> globalVarToLocalVar;
    globalVarToLocalVar.reserve(ew.wPiLits.size() + ew.nodes.size() + 4);
    AagCircuit sub;
    sub.I = static_cast<std::uint32_t>(ew.wPiLits.size());
    sub.L = 0;
    sub.O = static_cast<std::uint32_t>(ew.wPoVars.size());
    sub.A = static_cast<std::uint32_t>(ew.nodes.size());
    sub.M = sub.I + sub.A;

    sub.inputs.reserve(sub.I);
    for (std::uint32_t i = 0; i < sub.I; ++i) {
        const std::uint32_t localVar = i + 1;
        globalVarToLocalVar[ew.wPiLits[i] >> 1] = localVar;
        sub.inputs.push_back(localVar << 1);
    }
    for (std::uint32_t i = 0; i < sub.A; ++i) {
        globalVarToLocalVar[ew.nodes[i]] = sub.I + 1 + i;
    }

    auto mapLit = [&](std::uint32_t glit) -> std::uint32_t {
        if (glit <= 1) return glit;
        const auto it = globalVarToLocalVar.find(glit >> 1);
        if (it == globalVarToLocalVar.end()) {
            throw std::runtime_error("unmapped literal during window extraction");
        }
        return (it->second << 1) | (glit & 1u);
    };

    sub.outputs.reserve(sub.O);
    for (std::uint32_t pv : ew.wPoVars) {
        sub.outputs.push_back(globalVarToLocalVar.at(pv) << 1);
    }
    sub.ands.reserve(sub.A);
    for (std::uint32_t v : ew.nodes) {
        const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[v])];
        AndDef ad;
        ad.lhs = globalVarToLocalVar.at(v) << 1;
        ad.rhs0 = mapLit(a.rhs0);
        ad.rhs1 = mapLit(a.rhs1);
        if (ad.rhs0 < ad.rhs1) std::swap(ad.rhs0, ad.rhs1);
        sub.ands.push_back(ad);
    }

    char prefix[32];
    std::snprintf(prefix, sizeof(prefix), "win_%02zu", ew.index);
    const fs::path aagPath = outDir / (std::string(prefix) + ".aag");
    const fs::path manPath = outDir / (std::string(prefix) + ".win.json");
    writeAag(aagPath.string(), sub);

    std::ofstream mf(manPath);
    if (!mf) throw std::runtime_error("cannot write manifest: " + manPath.string());
    mf << "{\n"
       << "  \"index\": " << ew.index << ",\n"
       << "  \"aag\": \"" << aagPath.string() << "\",\n"
       << "  \"num_ands\": " << ew.nodes.size() << ",\n"
       << "  \"num_wpi\": " << ew.wPiLits.size() << ",\n"
       << "  \"num_wpo\": " << ew.wPoVars.size() << ",\n"
       << "  \"boundary_cost\": " << ew.boundaryCost << ",\n"
       << std::fixed << std::setprecision(4)
       << "  \"sat_score\": " << ew.satScore << ",\n"
       << "  \"mffc_sum\": " << ew.mffcSum << ",\n"
       << "  \"reconv_sum\": " << ew.reconvSum << ",\n"
       << "  \"hit_sum\": " << ew.hitSum << ",\n";
    mf << "  \"w_pi_lits\": [";
    for (std::size_t i = 0; i < ew.wPiLits.size(); ++i) {
        mf << ew.wPiLits[i] << (i + 1 < ew.wPiLits.size() ? "," : "");
    }
    mf << "],\n  \"w_po_vars\": [";
    for (std::size_t i = 0; i < ew.wPoVars.size(); ++i) {
        mf << ew.wPoVars[i] << (i + 1 < ew.wPoVars.size() ? "," : "");
    }
    mf << "],\n  \"window_vars\": [";
    for (std::size_t i = 0; i < ew.nodes.size(); ++i) {
        mf << ew.nodes[i] << (i + 1 < ew.nodes.size() ? "," : "");
    }
    mf << "]\n}\n";
}

int cmdExtract(int argc, char** argv) {
    std::string inputPath;
    std::string outDir;
    std::string mode = "topo";
    std::string scoresPath;
    std::size_t windowSize = 11500;
    std::size_t maxWindows = 12;
    double shiftFrac = 0.0;

    for (int i = 2; i < argc; ++i) {
        const std::string f = argv[i];
        auto need = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + f);
            return argv[++i];
        };
        if (f == "--input") inputPath = need();
        else if (f == "--out-dir") outDir = need();
        else if (f == "--mode") mode = need();
        else if (f == "--scores") scoresPath = need();
        else if (f == "--window-size") windowSize = std::max<std::size_t>(16, std::stoull(need()));
        else if (f == "--max-windows") maxWindows = std::max<std::size_t>(1, std::stoull(need()));
        else if (f == "--shift") shiftFrac = std::stod(need());
        else throw std::invalid_argument("unknown extract flag: " + f);
    }
    if (inputPath.empty() || outDir.empty()) {
        throw std::invalid_argument("extract requires --input and --out-dir");
    }
    fs::create_directories(outDir);

    const AagCircuit c = readAag(inputPath);
    const GraphView g = buildGraphView(c);
    const auto hotspots = readHotspots(scoresPath);
    const std::size_t N = g.topoAnds.size();

    std::vector<ExtractedWindow> windows;
    if (N == 0) {
        std::cout << "{\"windows\": []}\n";
        return 0;
    }

    if (mode == "topo" || hotspots.empty()) {
        // Shifted contiguous topological intervals (automatically 100% convex!)
        const std::size_t nWin = std::max<std::size_t>(
            1, static_cast<std::size_t>(std::llround(static_cast<double>(N) / static_cast<double>(windowSize))));
        const std::size_t step = (N + nWin - 1) / nWin;
        const std::size_t offset = static_cast<std::size_t>(std::llround(shiftFrac * static_cast<double>(step)));

        std::vector<std::pair<std::size_t, std::size_t>> spans;
        if (offset == 0 || nWin == 1) {
            for (std::size_t k = 0; k < nWin; ++k) {
                const std::size_t lo = k * step;
                const std::size_t hi = std::min(N, (k + 1) * step);
                if (lo < hi) spans.emplace_back(lo, hi);
            }
        } else {
            // Shifted windows: [offset, offset+step), [offset+step, ...), plus tail if large enough
            for (std::size_t lo = offset; lo < N; lo += step) {
                const std::size_t hi = std::min(N, lo + step);
                if (hi - lo >= std::max<std::size_t>(16, step / 3)) {
                    spans.emplace_back(lo, hi);
                }
            }
            if (spans.empty()) spans.emplace_back(0, N);
        }

        for (std::size_t k = 0; k < spans.size() && windows.size() < maxWindows; ++k) {
            std::vector<std::uint32_t> nodes(g.topoAnds.begin() + static_cast<std::ptrdiff_t>(spans[k].first),
                                             g.topoAnds.begin() + static_cast<std::ptrdiff_t>(spans[k].second));
            auto ew = materializeWindow(c, g, nodes, hotspots, windows.size());
            if (!ew.wPoVars.empty()) windows.push_back(std::move(ew));
        }
    } else if (mode == "sat-guided") {
        // SAT-guided Adaptive Window Selection:
        // 1. Score candidate overlapping topological blocks & hotspot-seeded boundary-minimizing cones
        // 2. Enforce exact DAG convexity via convexClosure()
        // 3. Rank by S(W) = 0.35*M(W) + 0.30*R(W) + 0.25*P(W) - 0.20*B(W) (normalized) and pick diverse non-overlapping Top-K!
        const std::size_t targetSz = std::min(N, windowSize);
        const std::size_t nVars = static_cast<std::size_t>(g.maxVar) + 1;

        // Sort AND vars by descending hotspot score
        std::vector<std::pair<double, std::uint32_t>> rankedSeeds;
        rankedSeeds.reserve(N);
        for (std::uint32_t v : g.topoAnds) {
            double sc = 0.0;
            auto it = hotspots.find(v);
            if (it != hotspots.end()) sc = it->second.combined;
            rankedSeeds.emplace_back(sc, v);
        }
        std::sort(rankedSeeds.begin(), rankedSeeds.end(),
                  [](const auto& a, const auto& b) { return a.first > b.first; });

        std::vector<ExtractedWindow> candidates;
        std::vector<std::uint8_t> usedSeed(nVars, 0);

        // Candidate family A: Boundary-minimizing cone growth around top SAT hotspot seeds
        const std::size_t numSeedsToTry = std::min<std::size_t>(maxWindows * 3, 18);
        for (const auto& [sc, seedVar] : rankedSeeds) {
            if (candidates.size() >= numSeedsToTry) break;
            if (usedSeed[seedVar]) continue;

            // Restrict growth to a topological band of width ~1.35 * targetSz around seedVar
            // so convexClosure stays tightly bounded around targetSz!
            const std::size_t sp = g.topoPos[seedVar];
            const std::size_t bandHalf = std::max<std::size_t>(targetSz * 65 / 100, 32);
            const std::size_t bandLo = sp > bandHalf ? sp - bandHalf : 0;
            const std::size_t bandHi = std::min(N, sp + bandHalf);

            std::vector<std::uint8_t> inW(nVars, 0);
            std::vector<std::uint8_t> inFrontier(nVars, 0);
            std::vector<std::uint32_t> grown;
            grown.reserve(targetSz);

            // Max-heap on (neighbor hotspot priority - boundary fanout penalty, var)
            using HeapItem = std::pair<double, std::uint32_t>;
            std::priority_queue<HeapItem> pq;
            auto pushCand = [&](std::uint32_t u) {
                if (u == 0 || g.andIdx[u] < 0 || inW[u] || inFrontier[u]) return;
                const std::uint32_t up = g.topoPos[u];
                if (up < bandLo || up >= bandHi) return;
                inFrontier[u] = 1;
                double hsc = 0.0;
                auto it = hotspots.find(u);
                if (it != hotspots.end()) hsc = it->second.combined;
                // Prefer low-fanout internal nodes to keep window boundary B(W) compact!
                const double prio = hsc - 0.12 * std::log1p(static_cast<double>(g.fanoutCnt[u]));
                pq.emplace(prio, u);
            };

            inW[seedVar] = 1;
            grown.push_back(seedVar);
            {
                const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[seedVar])];
                pushCand(a.rhs0 >> 1);
                pushCand(a.rhs1 >> 1);
                for (std::uint32_t w : g.fanouts[seedVar]) pushCand(w);
            }

            const std::size_t growCap = std::max<std::size_t>(16, targetSz * 85 / 100);
            while (!pq.empty() && grown.size() < growCap) {
                const std::uint32_t u = pq.top().second;
                pq.pop();
                if (inW[u]) continue;
                inW[u] = 1;
                grown.push_back(u);
                const auto& a = c.ands[static_cast<std::size_t>(g.andIdx[u])];
                pushCand(a.rhs0 >> 1);
                pushCand(a.rhs1 >> 1);
                for (std::uint32_t w : g.fanouts[u]) pushCand(w);
            }

            // Enforce 100% mathematical DAG convexity!
            auto closed = convexClosure(c, g, grown);
            // If closure grew slightly too big, fall back to the tight contiguous topo slice around seed
            if (closed.size() > targetSz * 14 / 10) {
                const std::size_t lo = sp > targetSz / 2 ? sp - targetSz / 2 : 0;
                const std::size_t hi = std::min(N, lo + targetSz);
                closed.assign(g.topoAnds.begin() + static_cast<std::ptrdiff_t>(lo),
                              g.topoAnds.begin() + static_cast<std::ptrdiff_t>(hi));
            }
            for (std::uint32_t v : closed) usedSeed[v] = 1;
            if (closed.size() >= std::min<std::size_t>(N, std::max<std::size_t>(16, targetSz / 4))) {
                auto ew = materializeWindow(c, g, closed, hotspots, candidates.size());
                if (!ew.wPoVars.empty()) candidates.push_back(std::move(ew));
            }
        }

        // Candidate family B: Also add sliding 50%-overlap topological slices so no high-score band is missed
        const std::size_t slideStep = std::max<std::size_t>(16, targetSz / 2);
        for (std::size_t lo = 0; lo < N; lo += slideStep) {
            const std::size_t hi = std::min(N, lo + targetSz);
            if (hi - lo < std::min<std::size_t>(N, std::max<std::size_t>(16, targetSz / 3))) break;
            std::vector<std::uint32_t> slice(g.topoAnds.begin() + static_cast<std::ptrdiff_t>(lo),
                                             g.topoAnds.begin() + static_cast<std::ptrdiff_t>(hi));
            auto ew = materializeWindow(c, g, slice, hotspots, candidates.size());
            if (!ew.wPoVars.empty()) candidates.push_back(std::move(ew));
            if (hi == N) break;
        }

        // Normalize M(W), R(W), P(W), B(W) and score: S(W) = 0.35*M + 0.30*R + 0.25*P - 0.20*B
        double maxM = 1e-9, maxR = 1e-9, maxP = 1e-9, maxB = 1e-9;
        for (const auto& w : candidates) {
            const double sz = static_cast<double>(std::max<std::size_t>(1, w.nodes.size()));
            maxM = std::max(maxM, w.mffcSum / sz);
            maxR = std::max(maxR, w.reconvSum / sz);
            maxP = std::max(maxP, w.hitSum / sz);
            maxB = std::max(maxB, static_cast<double>(w.boundaryCost) / sz);
        }
        for (auto& w : candidates) {
            const double sz = static_cast<double>(std::max<std::size_t>(1, w.nodes.size()));
            const double mN = (w.mffcSum / sz) / maxM;
            const double rN = (w.reconvSum / sz) / maxR;
            const double pN = (w.hitSum / sz) / maxP;
            const double bN = (static_cast<double>(w.boundaryCost) / sz) / maxB;
            w.satScore = 0.35 * mN + 0.30 * rN + 0.25 * pN - 0.20 * bN;
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const auto& a, const auto& b) { return a.satScore > b.satScore; });

        // Select Top-K windows with <= 35% node overlap to maximize circuit coverage
        std::vector<std::uint8_t> covered(nVars, 0);
        for (auto& cand : candidates) {
            if (windows.size() >= maxWindows) break;
            std::size_t ov = 0;
            for (std::uint32_t v : cand.nodes) {
                if (covered[v]) ++ov;
            }
            if (!windows.empty() && static_cast<double>(ov) / static_cast<double>(cand.nodes.size()) > 0.35) {
                continue;
            }
            for (std::uint32_t v : cand.nodes) covered[v] = 1;
            cand.index = windows.size();
            windows.push_back(std::move(cand));
        }
    } else {
        throw std::invalid_argument("mode must be topo or sat-guided");
    }

    for (const auto& ew : windows) {
        writeWindowArtifacts(c, g, ew, fs::path(outDir));
    }

    // Emit summary JSON to stdout
    std::cout << "{\n  \"mode\": \"" << mode << "\",\n  \"global_ands\": " << c.A
              << ",\n  \"global_latches\": " << c.L << ",\n  \"windows\": [\n";
    for (std::size_t i = 0; i < windows.size(); ++i) {
        const auto& w = windows[i];
        char prefix[32];
        std::snprintf(prefix, sizeof(prefix), "win_%02zu", w.index);
        std::cout << "    {\"index\": " << w.index
                  << ", \"aag\": \"" << (fs::path(outDir) / (std::string(prefix) + ".aag")).string() << "\""
                  << ", \"manifest\": \"" << (fs::path(outDir) / (std::string(prefix) + ".win.json")).string() << "\""
                  << ", \"num_ands\": " << w.nodes.size()
                  << ", \"num_wpi\": " << w.wPiLits.size()
                  << ", \"num_wpo\": " << w.wPoVars.size()
                  << ", \"boundary_cost\": " << w.boundaryCost
                  << std::fixed << std::setprecision(4)
                  << ", \"sat_score\": " << w.satScore << "}"
                  << (i + 1 < windows.size() ? "," : "") << "\n";
    }
    std::cout << "  ]\n}\n";
    return 0;
}

// ============================================================================
// Subcommand 3: stitch (Acyclic Sequential-Safe Window Stitching + Strashing)
// ============================================================================
std::vector<std::uint32_t> parseJsonUintArray(const std::string& jsonText, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    const auto pos = jsonText.find(needle);
    if (pos == std::string::npos) throw std::runtime_error("missing key in manifest: " + key);
    const auto lb = jsonText.find('[', pos);
    const auto rb = jsonText.find(']', lb);
    if (lb == std::string::npos || rb == std::string::npos) {
        throw std::runtime_error("malformed array for key: " + key);
    }
    std::vector<std::uint32_t> vals;
    const std::string body = jsonText.substr(lb + 1, rb - lb - 1);
    std::size_t i = 0;
    while (i < body.size()) {
        while (i < body.size() && (body[i] < '0' || body[i] > '9')) ++i;
        if (i >= body.size()) break;
        std::uint32_t v = 0;
        while (i < body.size() && body[i] >= '0' && body[i] <= '9') {
            v = v * 10u + static_cast<std::uint32_t>(body[i] - '0');
            ++i;
        }
        vals.push_back(v);
    }
    return vals;
}

struct StrashBuilder {
    std::uint32_t nextVar = 1;
    std::vector<AndDef> ands;
    std::unordered_map<std::uint64_t, std::uint32_t> strash;  // packed(min,max) -> even lhs lit

    explicit StrashBuilder(std::uint32_t firstAndVar) : nextVar(firstAndVar) {}

    std::uint32_t makeAnd(std::uint32_t a, std::uint32_t b) {
        if (a == 0 || b == 0) return 0;
        if (a == 1) return b;
        if (b == 1) return a;
        if (a == b) return a;
        if (a == (b ^ 1u)) return 0;
        if (a < b) std::swap(a, b);  // AIGER 1.9 canonical order: rhs0 >= rhs1
        const std::uint64_t key = (static_cast<std::uint64_t>(a) << 32) | static_cast<std::uint64_t>(b);
        auto it = strash.find(key);
        if (it != strash.end()) return it->second;
        const std::uint32_t lhs = (nextVar++) << 1;
        ands.push_back({lhs, a, b});
        strash.emplace(key, lhs);
        return lhs;
    }
};

AagCircuit compactAag(const AagCircuit& raw) {
    // Re-index live reachable ANDs in strict topological order (M = I + L + A_live)
    const GraphView g = buildGraphView(raw);
    const std::size_t nVars = static_cast<std::size_t>(g.maxVar) + 1;

    // Mark reachable from global POs and Latch next-state Ds
    std::vector<std::uint8_t> live(nVars, 0);
    std::vector<std::uint32_t> stack;
    for (auto l : raw.outputs) {
        const std::uint32_t v = l >> 1;
        if (g.andIdx[v] >= 0 && !live[v]) {
            live[v] = 1;
            stack.push_back(v);
        }
    }
    for (const auto& l : raw.latches) {
        const std::uint32_t v = l.nextLit >> 1;
        if (g.andIdx[v] >= 0 && !live[v]) {
            live[v] = 1;
            stack.push_back(v);
        }
    }
    while (!stack.empty()) {
        const std::uint32_t v = stack.back();
        stack.pop_back();
        const auto& a = raw.ands[static_cast<std::size_t>(g.andIdx[v])];
        for (std::uint32_t rhs : {a.rhs0, a.rhs1}) {
            const std::uint32_t u = rhs >> 1;
            if (g.andIdx[u] >= 0 && !live[u]) {
                live[u] = 1;
                stack.push_back(u);
            }
        }
    }

    AagCircuit out;
    out.I = raw.I;
    out.L = raw.L;
    out.O = raw.O;
    out.trailingLines = raw.trailingLines;

    std::vector<std::uint32_t> varMap(nVars, 0);
    std::uint32_t curVar = 1;
    out.inputs.reserve(raw.I);
    for (auto lit : raw.inputs) {
        const std::uint32_t nv = curVar++;
        varMap[lit >> 1] = nv;
        out.inputs.push_back(nv << 1);
    }
    out.latches.reserve(raw.L);
    for (const auto& l : raw.latches) {
        const std::uint32_t nv = curVar++;
        varMap[l.qLit >> 1] = nv;
        LatchDef ld;
        ld.qLit = nv << 1;
        ld.nextLit = l.nextLit;  // remapped below
        if (!l.initToken.empty()) {
            // If initToken equals old qLit (AIGER undef), remap to new qLit; else preserve "0"/"1"
            if (l.initToken == std::to_string(l.qLit)) {
                ld.initToken = std::to_string(ld.qLit);
            } else {
                ld.initToken = l.initToken;
            }
        }
        out.latches.push_back(std::move(ld));
    }

    for (std::uint32_t v : g.topoAnds) {
        if (live[v]) varMap[v] = curVar++;
    }

    auto mapLit = [&](std::uint32_t lit) -> std::uint32_t {
        if (lit <= 1) return lit;
        return (varMap[lit >> 1] << 1) | (lit & 1u);
    };

    for (auto& l : out.latches) l.nextLit = mapLit(l.nextLit);
    out.outputs.reserve(raw.O);
    for (auto lit : raw.outputs) out.outputs.push_back(mapLit(lit));
    out.ands.reserve(raw.A);
    for (std::uint32_t v : g.topoAnds) {
        if (!live[v]) continue;
        const auto& a = raw.ands[static_cast<std::size_t>(g.andIdx[v])];
        std::uint32_t r0 = mapLit(a.rhs0);
        std::uint32_t r1 = mapLit(a.rhs1);
        if (r0 < r1) std::swap(r0, r1);
        out.ands.push_back({varMap[v] << 1, r0, r1});
    }
    out.A = static_cast<std::uint32_t>(out.ands.size());
    out.M = out.I + out.L + out.A;
    return out;
}

int cmdStitch(int argc, char** argv) {
    std::string globalPath, manifestPath, optWinPath, outputPath;
    for (int i = 2; i < argc; ++i) {
        const std::string f = argv[i];
        auto need = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + f);
            return argv[++i];
        };
        if (f == "--global") globalPath = need();
        else if (f == "--manifest") manifestPath = need();
        else if (f == "--opt-win") optWinPath = need();
        else if (f == "--output") outputPath = need();
        else throw std::invalid_argument("unknown stitch flag: " + f);
    }
    if (globalPath.empty() || manifestPath.empty() || optWinPath.empty() || outputPath.empty()) {
        throw std::invalid_argument("stitch requires --global, --manifest, --opt-win, --output");
    }

    const AagCircuit glob = readAag(globalPath);
    const GraphView gg = buildGraphView(glob);
    const AagCircuit optW = readAag(optWinPath);
    const GraphView gw = buildGraphView(optW);

    std::ifstream mf(manifestPath);
    if (!mf) throw std::runtime_error("cannot open manifest: " + manifestPath);
    const std::string mtext((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    const auto wPiLits = parseJsonUintArray(mtext, "w_pi_lits");
    const auto wPoVars = parseJsonUintArray(mtext, "w_po_vars");
    const auto winVars = parseJsonUintArray(mtext, "window_vars");

    if (optW.L != 0) throw std::runtime_error("optimized window must be combinational (L=0)");
    if (optW.I != wPiLits.size() || optW.O != wPoVars.size()) {
        throw std::runtime_error("window I/O count mismatch between manifest and opt-win");
    }

    const std::size_t nGlobVars = static_cast<std::size_t>(gg.maxVar) + 1;
    std::vector<std::uint8_t> inWin(nGlobVars, 0);
    for (std::uint32_t v : winVars) inWin[v] = 1;

    // Build stitched circuit with online strashing using DFS/memoized topological evaluation
    // Guarantees exact acyclicity check (state: 0=unvisited, 1=visiting, 2=done)
    AagCircuit stitched;
    stitched.I = glob.I;
    stitched.L = glob.L;
    stitched.O = glob.O;
    stitched.trailingLines = glob.trailingLines;

    std::vector<std::uint32_t> newLitOfGlobVar(nGlobVars, 0);
    std::vector<std::uint8_t> state(nGlobVars, 0);
    state[0] = 2;
    newLitOfGlobVar[0] = 0;

    std::uint32_t curVar = 1;
    stitched.inputs.reserve(glob.I);
    for (auto lit : glob.inputs) {
        const std::uint32_t nv = curVar++;
        stitched.inputs.push_back(nv << 1);
        newLitOfGlobVar[lit >> 1] = nv << 1;
        state[lit >> 1] = 2;
    }
    stitched.latches.reserve(glob.L);
    for (const auto& l : glob.latches) {
        const std::uint32_t nv = curVar++;
        LatchDef ld;
        ld.qLit = nv << 1;
        ld.nextLit = 0;
        if (!l.initToken.empty()) {
            ld.initToken = (l.initToken == std::to_string(l.qLit)) ? std::to_string(ld.qLit) : l.initToken;
        }
        stitched.latches.push_back(std::move(ld));
        newLitOfGlobVar[l.qLit >> 1] = nv << 1;
        state[l.qLit >> 1] = 2;
    }

    StrashBuilder sb(curVar);
    bool windowEvaluated = false;

    std::function<std::uint32_t(std::uint32_t)> evalGlobLit;
    auto evaluateWindow = [&]() {
        if (windowEvaluated) return;
        windowEvaluated = true;
        // 1. Evaluate all W_PI global literals first
        const std::size_t nWinVars = static_cast<std::size_t>(gw.maxVar) + 1;
        std::vector<std::uint32_t> optLitMap(nWinVars, 0);
        for (std::size_t i = 0; i < optW.inputs.size(); ++i) {
            optLitMap[optW.inputs[i] >> 1] = evalGlobLit(wPiLits[i]);
        }
        auto mapOpt = [&](std::uint32_t olit) -> std::uint32_t {
            if (olit <= 1) return olit;
            return optLitMap[olit >> 1] ^ (olit & 1u);
        };
        // 2. Evaluate optW internal ANDs in topological order into global StrashBuilder
        for (std::uint32_t wv : gw.topoAnds) {
            const auto& a = optW.ands[static_cast<std::size_t>(gw.andIdx[wv])];
            optLitMap[wv] = sb.makeAnd(mapOpt(a.rhs0), mapOpt(a.rhs1));
        }
        // 3. Bind every W_PO global variable to its optimized literal!
        for (std::size_t m = 0; m < wPoVars.size(); ++m) {
            const std::uint32_t gVar = wPoVars[m];
            newLitOfGlobVar[gVar] = mapOpt(optW.outputs[m]);
            state[gVar] = 2;
        }
    };

    evalGlobLit = [&](std::uint32_t glit) -> std::uint32_t {
        if (glit <= 1) return glit;
        const std::uint32_t v = glit >> 1;
        const std::uint32_t pol = glit & 1u;
        if (state[v] == 2) return newLitOfGlobVar[v] ^ pol;
        if (state[v] == 1) {
            throw std::runtime_error("combinational cycle detected during window stitching!");
        }
        if (inWin[v]) {
            evaluateWindow();
            if (state[v] != 2) {
                throw std::runtime_error("non-W_PO internal window variable referenced externally!");
            }
            return newLitOfGlobVar[v] ^ pol;
        }
        state[v] = 1;
        const auto& a = glob.ands[static_cast<std::size_t>(gg.andIdx[v])];
        const std::uint32_t l0 = evalGlobLit(a.rhs0);
        const std::uint32_t l1 = evalGlobLit(a.rhs1);
        newLitOfGlobVar[v] = sb.makeAnd(l0, l1);
        state[v] = 2;
        return newLitOfGlobVar[v] ^ pol;
    };

    // Evaluate all global POs and Latch next-state Ds
    stitched.outputs.reserve(glob.O);
    for (auto lit : glob.outputs) {
        stitched.outputs.push_back(evalGlobLit(lit));
    }
    for (std::size_t i = 0; i < glob.latches.size(); ++i) {
        stitched.latches[i].nextLit = evalGlobLit(glob.latches[i].nextLit);
    }
    stitched.ands = std::move(sb.ands);
    stitched.A = static_cast<std::uint32_t>(stitched.ands.size());
    stitched.M = stitched.I + stitched.L + stitched.A;

    const AagCircuit finalCompact = compactAag(stitched);
    writeAag(outputPath, finalCompact);

    std::cout << "{\"ok\": true, \"before_ands\": " << glob.A
              << ", \"after_ands\": " << finalCompact.A
              << ", \"delta\": " << (static_cast<std::int64_t>(glob.A) - static_cast<std::int64_t>(finalCompact.A))
              << ", \"latches\": " << finalCompact.L << "}\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "Usage: aig_window <fingerprint|extract|stitch> [options]\n";
            return 1;
        }
        const std::string cmd = argv[1];
        if (cmd == "fingerprint") return cmdFingerprint(argc, argv);
        if (cmd == "extract") return cmdExtract(argc, argv);
        if (cmd == "stitch") return cmdStitch(argc, argv);
        std::cerr << "Unknown subcommand: " << cmd << '\n';
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "aig_window error: " << ex.what() << '\n';
        return 1;
    }
}
