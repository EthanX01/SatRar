// Windowed Boolean Equality Saturation (E-Graph) Kick for Sequential ASCII AIGER (.aag)
// Inspired by E-Syn (DAC'24), E-morphic (DAC'24/25), and BoolE (DAC'25):
//   - Extracts multi-gate reconvergent windows (up to 40 gates) on the combinational AIG frame
//   - Runs Union-Find E-Graph Equality Saturation over {AND, OR, NOT, XOR, MUX} with:
//       * Associativity & Commutativity (AND/OR/XOR)
//       * Bidirectional Distributivity (AND/OR, OR/AND, AND/XOR)
//       * De Morgan, Absorption, Idempotence, Annihilation
//       * BoolE R2 Structural XOR & MUX recognition + factoring + redundant-select collapse
//   - Global-strash-aware extraction (existing outer AIG nodes cost 0!)
//   - Strictly preserves sequential .aag boundary: PI order, PO order, Latch (Q, D, init), symbols.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

struct SeqAag {
  uint32_t M = 0, I = 0, L = 0, O = 0, A = 0;
  std::vector<uint32_t> pi_lits;
  struct Latch {
    uint32_t q_lit = 0, d_lit = 0;
    std::string init_token;
  };
  std::vector<Latch> latches;
  std::vector<uint32_t> po_lits;
  struct And {
    uint32_t lhs = 0, r0 = 0, r1 = 0;
  };
  std::vector<And> ands;
  std::vector<std::string> trailing;
};

SeqAag read_seq_aag(std::string const& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("Cannot open: " + path);
  SeqAag d;
  std::string line;
  auto next_line = [&](std::string& out) -> bool {
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (!line.empty()) { out = line; return true; }
    }
    return false;
  };
  if (!next_line(line)) throw std::runtime_error("Empty .aag");
  {
    std::istringstream iss(line);
    std::string tag;
    if (!(iss >> tag >> d.M >> d.I >> d.L >> d.O >> d.A) || tag != "aag")
      throw std::runtime_error("Bad header: " + line);
  }
  d.pi_lits.reserve(d.I);
  for (uint32_t i = 0; i < d.I; ++i) {
    if (!next_line(line)) throw std::runtime_error("Truncated PIs");
    d.pi_lits.push_back(static_cast<uint32_t>(std::stoul(line)));
  }
  d.latches.reserve(d.L);
  for (uint32_t i = 0; i < d.L; ++i) {
    if (!next_line(line)) throw std::runtime_error("Truncated latches");
    std::istringstream iss(line);
    SeqAag::Latch lat;
    if (!(iss >> lat.q_lit >> lat.d_lit)) throw std::runtime_error("Bad latch");
    iss >> lat.init_token;
    d.latches.push_back(std::move(lat));
  }
  d.po_lits.reserve(d.O);
  for (uint32_t i = 0; i < d.O; ++i) {
    if (!next_line(line)) throw std::runtime_error("Truncated POs");
    d.po_lits.push_back(static_cast<uint32_t>(std::stoul(line)));
  }
  d.ands.reserve(d.A);
  for (uint32_t i = 0; i < d.A; ++i) {
    if (!next_line(line)) throw std::runtime_error("Truncated ANDs");
    std::istringstream iss(line);
    SeqAag::And g;
    if (!(iss >> g.lhs >> g.r0 >> g.r1)) throw std::runtime_error("Bad AND");
    d.ands.push_back(g);
  }
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    d.trailing.push_back(line);
  }
  return d;
}

// Compact live combinational AIG with online strash and refcounts.
struct LiveAig {
  uint32_t num_pis = 0;  // I + L
  std::vector<uint32_t> f0, f1;  // indexed by node id (0=const0, 1..num_pis=PI, >num_pis=AND)
  std::vector<int32_t> refs;
  std::vector<uint32_t> pos;  // O + L output literals (2*id | inv)
  std::unordered_map<uint64_t, uint32_t> strash;

  static uint64_t pack(uint32_t a, uint32_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<uint64_t>(a) << 32) | b;
  }

  void init(uint32_t n_pis) {
    num_pis = n_pis;
    f0.assign(n_pis + 1, 0);
    f1.assign(n_pis + 1, 0);
    refs.assign(n_pis + 1, 0);
  }

  bool is_and(uint32_t id) const { return id > num_pis; }

  uint32_t lookup_and(uint32_t a, uint32_t b) const {
    if (a == 0 || b == 0) return 0;
    if (a == 1) return b;
    if (b == 1) return a;
    if (a == b) return a;
    if ((a ^ b) == 1u) return 0;
    auto it = strash.find(pack(a, b));
    if (it != strash.end() && refs[it->second] > 0) return it->second * 2u;
    return UINT32_MAX;
  }

  uint32_t mk_and(uint32_t a, uint32_t b) {
    if (a == 0 || b == 0) return 0;
    if (a == 1) return b;
    if (b == 1) return a;
    if (a == b) return a;
    if ((a ^ b) == 1u) return 0;
    if (a > b) std::swap(a, b);
    uint64_t key = pack(a, b);
    auto it = strash.find(key);
    if (it != strash.end()) return it->second * 2u;
    uint32_t id = static_cast<uint32_t>(f0.size());
    f0.push_back(a);
    f1.push_back(b);
    refs.push_back(0);
    strash[key] = id;
    return id * 2u;
  }

  uint32_t mk_or(uint32_t a, uint32_t b) { return mk_and(a ^ 1u, b ^ 1u) ^ 1u; }
  uint32_t mk_xor(uint32_t a, uint32_t b) {
    return mk_or(mk_and(a, b ^ 1u), mk_and(a ^ 1u, b));
  }
  uint32_t mk_mux(uint32_t s, uint32_t t, uint32_t e) {
    return mk_or(mk_and(s, t), mk_and(s ^ 1u, e));
  }

  void compute_refs() {
    std::fill(refs.begin(), refs.end(), 0);
    std::vector<uint8_t> vis(f0.size(), 0);
    std::vector<uint32_t> stk;
    for (uint32_t p : pos) {
      uint32_t v = p >> 1;
      ++refs[v];
      if (is_and(v) && !vis[v]) { vis[v] = 1; stk.push_back(v); }
    }
    while (!stk.empty()) {
      uint32_t u = stk.back();
      stk.pop_back();
      uint32_t v0 = f0[u] >> 1, v1 = f1[u] >> 1;
      ++refs[v0];
      ++refs[v1];
      if (is_and(v0) && !vis[v0]) { vis[v0] = 1; stk.push_back(v0); }
      if (is_and(v1) && !vis[v1]) { vis[v1] = 1; stk.push_back(v1); }
    }
  }

  uint32_t count_live_ands() const {
    uint32_t c = 0;
    for (uint32_t id = num_pis + 1; id < f0.size(); ++id)
      if (refs[id] > 0) ++c;
    return c;
  }
};

LiveAig seq_aag_to_live(SeqAag const& d) {
  LiveAig g;
  g.init(d.I + d.L);
  std::vector<uint32_t> var_lit(d.M + 1, UINT32_MAX);
  var_lit[0] = 0;
  uint32_t pi_idx = 1;
  for (uint32_t lit : d.pi_lits) var_lit[lit >> 1] = (pi_idx++) * 2u;
  for (auto const& lat : d.latches) var_lit[lat.q_lit >> 1] = (pi_idx++) * 2u;

  std::vector<int32_t> and_idx(d.M + 1, -1);
  for (size_t i = 0; i < d.ands.size(); ++i) and_idx[d.ands[i].lhs >> 1] = static_cast<int32_t>(i);

  auto resolve = [&](uint32_t lit) -> uint32_t {
    uint32_t rv = lit >> 1;
    if (var_lit[rv] == UINT32_MAX) {
      std::vector<std::pair<uint32_t, bool>> stk{{rv, false}};
      while (!stk.empty()) {
        auto [v, exp] = stk.back();
        stk.pop_back();
        if (var_lit[v] != UINT32_MAX) continue;
        int32_t idx = and_idx[v];
        if (idx < 0) throw std::runtime_error("Undefined var");
        auto const& a = d.ands[idx];
        uint32_t v0 = a.r0 >> 1, v1 = a.r1 >> 1;
        if (exp) {
          uint32_t l0 = var_lit[v0] ^ (a.r0 & 1u);
          uint32_t l1 = var_lit[v1] ^ (a.r1 & 1u);
          var_lit[v] = g.mk_and(l0, l1);
        } else {
          stk.push_back({v, true});
          if (var_lit[v1] == UINT32_MAX) stk.push_back({v1, false});
          if (var_lit[v0] == UINT32_MAX) stk.push_back({v0, false});
        }
      }
    }
    return var_lit[rv] ^ (lit & 1u);
  };

  for (uint32_t p : d.po_lits) g.pos.push_back(resolve(p));
  for (auto const& lat : d.latches) g.pos.push_back(resolve(lat.d_lit));
  g.compute_refs();
  return g;
}

uint32_t write_live_to_seq_aag(std::string const& path, LiveAig const& g, SeqAag const& orig) {
  std::vector<uint32_t> new_lit(g.f0.size(), UINT32_MAX);
  new_lit[0] = 0;
  for (uint32_t i = 1; i <= g.num_pis; ++i) new_lit[i] = i * 2u;

  struct OutAnd { uint32_t lhs, r0, r1; };
  std::vector<OutAnd> out_ands;
  uint32_t next_var = g.num_pis + 1;

  auto emit_rec = [&](uint32_t root_lit) -> uint32_t {
    uint32_t rv = root_lit >> 1;
    if (new_lit[rv] == UINT32_MAX) {
      std::vector<std::pair<uint32_t, bool>> stk{{rv, false}};
      while (!stk.empty()) {
        auto [v, exp] = stk.back();
        stk.pop_back();
        if (new_lit[v] != UINT32_MAX) continue;
        uint32_t v0 = g.f0[v] >> 1, v1 = g.f1[v] >> 1;
        if (exp) {
          uint32_t l0 = new_lit[v0] ^ (g.f0[v] & 1u);
          uint32_t l1 = new_lit[v1] ^ (g.f1[v] & 1u);
          if (l0 < l1) std::swap(l0, l1);
          uint32_t lhs = (next_var++) * 2u;
          new_lit[v] = lhs;
          out_ands.push_back({lhs, l0, l1});
        } else {
          stk.push_back({v, true});
          if (new_lit[v1] == UINT32_MAX) stk.push_back({v1, false});
          if (new_lit[v0] == UINT32_MAX) stk.push_back({v0, false});
        }
      }
    }
    return new_lit[rv] ^ (root_lit & 1u);
  };

  std::vector<uint32_t> out_pos;
  out_pos.reserve(g.pos.size());
  for (uint32_t p : g.pos) out_pos.push_back(emit_rec(p));

  uint32_t A_new = static_cast<uint32_t>(out_ands.size());
  uint32_t M_new = orig.I + orig.L + A_new;
  std::ofstream out(path);
  if (!out) throw std::runtime_error("Cannot open output: " + path);
  out << "aag " << M_new << ' ' << orig.I << ' ' << orig.L << ' ' << orig.O << ' ' << A_new << '\n';
  for (uint32_t i = 0; i < orig.I; ++i) out << (2u * (i + 1u)) << '\n';
  for (uint32_t l = 0; l < orig.L; ++l) {
    uint32_t q_lit = 2u * (orig.I + l + 1u);
    uint32_t d_lit = out_pos[orig.O + l];
    out << q_lit << ' ' << d_lit;
    if (!orig.latches[l].init_token.empty()) {
      if (orig.latches[l].init_token == "0" || orig.latches[l].init_token == "1") {
        out << ' ' << orig.latches[l].init_token;
      } else if (orig.latches[l].init_token == std::to_string(orig.latches[l].q_lit)) {
        out << ' ' << q_lit;
      } else {
        out << ' ' << orig.latches[l].init_token;
      }
    }
    out << '\n';
  }
  for (uint32_t o = 0; o < orig.O; ++o) out << out_pos[o] << '\n';
  for (auto const& a : out_ands) out << a.lhs << ' ' << a.r0 << ' ' << a.r1 << '\n';
  for (auto const& tl : orig.trailing) out << tl << '\n';
  return A_new;
}

// ---- Windowed Boolean E-Graph (Union-Find + Hashcons + Congruence Closure) ----
enum class Op : uint8_t { Const0, Const1, Var, Not, And, Or, Xor, Mux };

struct ENode {
  Op op;
  uint32_t c0 = 0, c1 = 0, c2 = 0;
  bool operator==(ENode const& o) const {
    return op == o.op && c0 == o.c0 && c1 == o.c1 && c2 == o.c2;
  }
};

struct ENodeHash {
  size_t operator()(ENode const& n) const noexcept {
    uint64_t h = static_cast<uint64_t>(n.op) * 0x9e3779b97f4a7c15ULL;
    h ^= n.c0 + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    h ^= n.c1 + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    h ^= n.c2 + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return static_cast<size_t>(h);
  }
};

class BoolEGraph {
 public:
  uint32_t c0_id = 0, c1_id = 1;

  BoolEGraph() {
    c0_id = add({Op::Const0, 0, 0, 0});
    c1_id = add({Op::Const1, 0, 0, 0});
  }

  uint32_t find(uint32_t id) {
    while (parent_[id] != id) {
      parent_[id] = parent_[parent_[id]];
      id = parent_[id];
    }
    return id;
  }

  ENode canonicalize(ENode n) {
    switch (n.op) {
      case Op::Const0:
      case Op::Const1:
      case Op::Var:
        return n;
      case Op::Not:
        n.c0 = find(n.c0);
        return n;
      case Op::And:
      case Op::Or:
      case Op::Xor:
        n.c0 = find(n.c0);
        n.c1 = find(n.c1);
        if (n.c0 > n.c1) std::swap(n.c0, n.c1);
        return n;
      case Op::Mux:
        n.c0 = find(n.c0);
        n.c1 = find(n.c1);
        n.c2 = find(n.c2);
        return n;
    }
    return n;
  }

  uint32_t add(ENode n) {
    n = canonicalize(n);
    auto it = hashcons_.find(n);
    if (it != hashcons_.end()) return find(it->second);
    uint32_t id = static_cast<uint32_t>(parent_.size());
    parent_.push_back(id);
    classes_.push_back({n});
    parents_of_.emplace_back();
    hashcons_[n] = id;
    auto reg = [&](uint32_t child) { parents_of_[child].push_back({n, id}); };
    if (n.op == Op::Not) reg(n.c0);
    else if (n.op == Op::And || n.op == Op::Or || n.op == Op::Xor) {
      reg(n.c0);
      if (n.c1 != n.c0) reg(n.c1);
    } else if (n.op == Op::Mux) {
      reg(n.c0);
      if (n.c1 != n.c0) reg(n.c1);
      if (n.c2 != n.c0 && n.c2 != n.c1) reg(n.c2);
    }
    ++total_nodes_;
    return id;
  }

  bool merge(uint32_t a, uint32_t b) {
    a = find(a);
    b = find(b);
    if (a == b) return false;
    if (classes_[a].size() < classes_[b].size()) std::swap(a, b);
    parent_[b] = a;
    for (auto const& n : classes_[b]) classes_[a].push_back(n);
    classes_[b].clear();
    for (auto const& p : parents_of_[b]) parents_of_[a].push_back(p);
    parents_of_[b].clear();
    worklist_.push_back(a);
    return true;
  }

  void rebuild() {
    while (!worklist_.empty()) {
      std::vector<uint32_t> todo;
      todo.swap(worklist_);
      for (uint32_t id : todo) {
        id = find(id);
        std::vector<std::pair<ENode, uint32_t>> new_parents;
        std::unordered_map<ENode, uint32_t, ENodeHash> seen;
        for (auto [pn, pclass] : parents_of_[id]) {
          hashcons_.erase(pn);
          ENode cn = canonicalize(pn);
          pclass = find(pclass);
          auto it = seen.find(cn);
          if (it != seen.end()) {
            merge(pclass, it->second);
          } else {
            seen[cn] = pclass;
            hashcons_[cn] = pclass;
            new_parents.push_back({cn, pclass});
          }
        }
        parents_of_[id] = std::move(new_parents);
      }
    }
    // Deduplicate canonicalized nodes per live e-class.
    for (uint32_t id = 0; id < parent_.size(); ++id) {
      if (parent_[id] != id) continue;
      std::unordered_set<ENode, ENodeHash> uniq;
      std::vector<ENode> kept;
      kept.reserve(classes_[id].size());
      for (auto n : classes_[id]) {
        n = canonicalize(n);
        if (uniq.insert(n).second) kept.push_back(n);
      }
      classes_[id] = std::move(kept);
    }
  }

  size_t num_classes() const { return parent_.size(); }
  size_t total_nodes() const { return total_nodes_; }
  std::vector<ENode> const& nodes_of(uint32_t id) { return classes_[find(id)]; }

  // Helper: find an e-class representing NOT(x) if already present (without creating explosion).
  uint32_t find_not(uint32_t x) {
    x = find(x);
    if (x == find(c0_id)) return find(c1_id);
    if (x == find(c1_id)) return find(c0_id);
    auto it = hashcons_.find({Op::Not, x, 0, 0});
    if (it != hashcons_.end()) return find(it->second);
    // Also check if x itself contains Not(y) -> then y is NOT(x)!
    for (auto const& n : classes_[x]) {
      if (n.op == Op::Not) return find(n.c0);
    }
    return UINT32_MAX;
  }

  // Run bounded Equality Saturation (BoolE + E-morphic rule set).
  void saturate(int max_iters = 4, size_t max_nodes = 1200) {
    struct PendingMerge { uint32_t a, b; };
    for (int iter = 0; iter < max_iters && total_nodes_ < max_nodes; ++iter) {
      std::vector<std::pair<uint32_t, ENode>> to_add;
      std::vector<PendingMerge> to_merge;
      const uint32_t C0 = find(c0_id), C1 = find(c1_id);
      const size_t n_cls = parent_.size();

      auto is_compl = [&](uint32_t x, uint32_t y) -> bool {
        x = find(x); y = find(y);
        uint32_t nx = find_not(x);
        return nx != UINT32_MAX && nx == y;
      };

      for (uint32_t cid = 0; cid < n_cls && total_nodes_ + to_add.size() < max_nodes; ++cid) {
        if (parent_[cid] != cid) continue;
        auto const& enodes = classes_[cid];
        for (auto const& n : enodes) {
          if (total_nodes_ + to_add.size() >= max_nodes) break;
          if (n.op == Op::Not) {
            uint32_t x = find(n.c0);
            if (x == C0) { to_merge.push_back({cid, C1}); continue; }
            if (x == C1) { to_merge.push_back({cid, C0}); continue; }
            for (auto const& cn : classes_[x]) {
              if (cn.op == Op::Not) to_merge.push_back({cid, find(cn.c0)});
              else if (cn.op == Op::And && iter < 2) {
                uint32_t na = add({Op::Not, cn.c0, 0, 0});
                uint32_t nb = add({Op::Not, cn.c1, 0, 0});
                to_add.push_back({cid, {Op::Or, na, nb, 0}});
              } else if (cn.op == Op::Or && iter < 2) {
                uint32_t na = add({Op::Not, cn.c0, 0, 0});
                uint32_t nb = add({Op::Not, cn.c1, 0, 0});
                to_add.push_back({cid, {Op::And, na, nb, 0}});
              } else if (cn.op == Op::Mux && iter < 2) {
                uint32_t nt = add({Op::Not, cn.c1, 0, 0});
                uint32_t ne = add({Op::Not, cn.c2, 0, 0});
                to_add.push_back({cid, {Op::Mux, cn.c0, nt, ne}});
              }
            }
          } else if (n.op == Op::And) {
            uint32_t a = find(n.c0), b = find(n.c1);
            if (a == C0 || b == C0) { to_merge.push_back({cid, C0}); continue; }
            if (a == C1) { to_merge.push_back({cid, b}); continue; }
            if (b == C1) { to_merge.push_back({cid, a}); continue; }
            if (a == b) { to_merge.push_back({cid, a}); continue; }
            if (is_compl(a, b)) { to_merge.push_back({cid, C0}); continue; }

            auto check_and_side = [&](uint32_t lhs, uint32_t rhs) {
              for (auto const& rn : classes_[rhs]) {
                if (total_nodes_ + to_add.size() >= max_nodes) break;
                // Absorption: a & (a | x) -> a ; a & (~a | x) -> a & x
                if (rn.op == Op::Or) {
                  uint32_t x = find(rn.c0), y = find(rn.c1);
                  if (x == lhs || y == lhs) { to_merge.push_back({cid, lhs}); continue; }
                  if (is_compl(x, lhs)) { to_add.push_back({cid, {Op::And, lhs, y, 0}}); continue; }
                  if (is_compl(y, lhs)) { to_add.push_back({cid, {Op::And, lhs, x, 0}}); continue; }
                  // Factor / Distributivity: a & (x | y) -> (a & x) | (a & y) (bounded to iter==0)
                  if (iter == 0 && total_nodes_ < max_nodes / 2) {
                    uint32_t ax = add({Op::And, lhs, x, 0});
                    uint32_t ay = add({Op::And, lhs, y, 0});
                    to_add.push_back({cid, {Op::Or, ax, ay, 0}});
                  }
                } else if (rn.op == Op::And) {
                  // Associativity: a & (x & y) -> (a & x) & y, (a & y) & x
                  uint32_t x = find(rn.c0), y = find(rn.c1);
                  if (x == lhs || y == lhs) { to_merge.push_back({cid, rhs}); continue; }
                  if (is_compl(x, lhs) || is_compl(y, lhs)) { to_merge.push_back({cid, C0}); continue; }
                  if (iter < 2) {
                    uint32_t ax = add({Op::And, lhs, x, 0});
                    to_add.push_back({cid, {Op::And, ax, y, 0}});
                    uint32_t ay = add({Op::And, lhs, y, 0});
                    to_add.push_back({cid, {Op::And, ay, x, 0}});
                  }
                } else if (rn.op == Op::Xor) {
                  // BoolE R2: a & (x ^ y) <-> (a & x) ^ (a & y)
                  uint32_t x = find(rn.c0), y = find(rn.c1);
                  if (x == lhs) { to_add.push_back({cid, {Op::And, lhs, add({Op::Not, y, 0, 0}), 0}}); continue; }
                  if (y == lhs) { to_add.push_back({cid, {Op::And, lhs, add({Op::Not, x, 0, 0}), 0}}); continue; }
                } else if (rn.op == Op::Mux) {
                  // s & mux(s, t, e) -> s & t ; ~s & mux(s, t, e) -> ~s & e
                  uint32_t s = find(rn.c0), t = find(rn.c1), e = find(rn.c2);
                  if (lhs == s) to_add.push_back({cid, {Op::And, lhs, t, 0}});
                  else if (is_compl(lhs, s)) to_add.push_back({cid, {Op::And, lhs, e, 0}});
                }
              }
            };
            check_and_side(a, b);
            check_and_side(b, a);

            // Reverse distributivity (factoring): (x | y) & (x | z) -> x | (y & z)
            for (auto const& an : classes_[a]) {
              if (an.op != Op::Or) continue;
              for (auto const& bn : classes_[b]) {
                if (bn.op != Op::Or) continue;
                uint32_t a0 = find(an.c0), a1 = find(an.c1), b0 = find(bn.c0), b1 = find(bn.c1);
                auto emit_fac = [&](uint32_t common, uint32_t u, uint32_t v) {
                  uint32_t uv = add({Op::And, u, v, 0});
                  to_add.push_back({cid, {Op::Or, common, uv, 0}});
                };
                if (a0 == b0) emit_fac(a0, a1, b1);
                else if (a0 == b1) emit_fac(a0, a1, b0);
                else if (a1 == b0) emit_fac(a1, a0, b1);
                else if (a1 == b1) emit_fac(a1, a0, b0);
                // XOR / MUX dual recognition via CNF form: (a | b) & (~a | ~b) -> a ^ b
                else if (is_compl(a0, b0) && is_compl(a1, b1)) to_add.push_back({cid, {Op::Xor, a0, a1, 0}});
                else if (is_compl(a0, b1) && is_compl(a1, b0)) to_add.push_back({cid, {Op::Xor, a0, a1, 0}});
              }
            }
          } else if (n.op == Op::Or) {
            uint32_t a = find(n.c0), b = find(n.c1);
            if (a == C1 || b == C1) { to_merge.push_back({cid, C1}); continue; }
            if (a == C0) { to_merge.push_back({cid, b}); continue; }
            if (b == C0) { to_merge.push_back({cid, a}); continue; }
            if (a == b) { to_merge.push_back({cid, a}); continue; }
            if (is_compl(a, b)) { to_merge.push_back({cid, C1}); continue; }

            auto check_or_side = [&](uint32_t lhs, uint32_t rhs) {
              for (auto const& rn : classes_[rhs]) {
                if (total_nodes_ + to_add.size() >= max_nodes) break;
                if (rn.op == Op::And) {
                  uint32_t x = find(rn.c0), y = find(rn.c1);
                  if (x == lhs || y == lhs) { to_merge.push_back({cid, lhs}); continue; }
                  if (is_compl(x, lhs)) { to_add.push_back({cid, {Op::Or, lhs, y, 0}}); continue; }
                  if (is_compl(y, lhs)) { to_add.push_back({cid, {Op::Or, lhs, x, 0}}); continue; }
                } else if (rn.op == Op::Or && iter < 2) {
                  uint32_t x = find(rn.c0), y = find(rn.c1);
                  if (x == lhs || y == lhs) { to_merge.push_back({cid, rhs}); continue; }
                  if (is_compl(x, lhs) || is_compl(y, lhs)) { to_merge.push_back({cid, C1}); continue; }
                  uint32_t ax = add({Op::Or, lhs, x, 0});
                  to_add.push_back({cid, {Op::Or, ax, y, 0}});
                  uint32_t ay = add({Op::Or, lhs, y, 0});
                  to_add.push_back({cid, {Op::Or, ay, x, 0}});
                }
              }
            };
            check_or_side(a, b);
            check_or_side(b, a);

            // Reverse distributivity & BoolE R2 XOR/MUX recognition: (x & y) | (x & z) -> x & (y | z)
            // (s & t) | (~s & e) -> mux(s, t, e) ; (a & ~b) | (~a & b) -> xor(a, b)
            for (auto const& an : classes_[a]) {
              if (an.op != Op::And) continue;
              for (auto const& bn : classes_[b]) {
                if (bn.op != Op::And) continue;
                uint32_t a0 = find(an.c0), a1 = find(an.c1), b0 = find(bn.c0), b1 = find(bn.c1);
                auto emit_fac = [&](uint32_t common, uint32_t u, uint32_t v) {
                  uint32_t uv = add({Op::Or, u, v, 0});
                  to_add.push_back({cid, {Op::And, common, uv, 0}});
                };
                if (a0 == b0) emit_fac(a0, a1, b1);
                else if (a0 == b1) emit_fac(a0, a1, b0);
                else if (a1 == b0) emit_fac(a1, a0, b1);
                else if (a1 == b1) emit_fac(a1, a0, b0);
                else if (is_compl(a0, b0)) {
                  if (is_compl(a1, b1)) to_add.push_back({cid, {Op::Xor, a0, b1, 0}});
                  else to_add.push_back({cid, {Op::Mux, a0, a1, b1}});
                } else if (is_compl(a0, b1)) {
                  if (is_compl(a1, b0)) to_add.push_back({cid, {Op::Xor, a0, b0, 0}});
                  else to_add.push_back({cid, {Op::Mux, a0, a1, b0}});
                } else if (is_compl(a1, b0)) {
                  if (is_compl(a0, b1)) to_add.push_back({cid, {Op::Xor, a1, b1, 0}});
                  else to_add.push_back({cid, {Op::Mux, a1, a0, b1}});
                } else if (is_compl(a1, b1)) {
                  if (is_compl(a0, b0)) to_add.push_back({cid, {Op::Xor, a1, b0, 0}});
                  else to_add.push_back({cid, {Op::Mux, a1, a0, b0}});
                }
              }
            }
          } else if (n.op == Op::Xor) {
            uint32_t a = find(n.c0), b = find(n.c1);
            if (a == b) { to_merge.push_back({cid, C0}); continue; }
            if (a == C0) { to_merge.push_back({cid, b}); continue; }
            if (b == C0) { to_merge.push_back({cid, a}); continue; }
            if (a == C1) { to_add.push_back({cid, {Op::Not, b, 0, 0}}); continue; }
            if (b == C1) { to_add.push_back({cid, {Op::Not, a, 0, 0}}); continue; }
            if (is_compl(a, b)) { to_merge.push_back({cid, C1}); continue; }
            // XOR associativity & cancellation: a ^ (a ^ y) -> y
            for (auto const& bn : classes_[b]) {
              if (bn.op == Op::Xor) {
                uint32_t x = find(bn.c0), y = find(bn.c1);
                if (x == a) to_merge.push_back({cid, y});
                else if (y == a) to_merge.push_back({cid, x});
                else if (iter < 2) {
                  uint32_t ax = add({Op::Xor, a, x, 0});
                  to_add.push_back({cid, {Op::Xor, ax, y, 0}});
                }
              }
            }
          } else if (n.op == Op::Mux) {
            uint32_t s = find(n.c0), t = find(n.c1), e = find(n.c2);
            if (s == C1) { to_merge.push_back({cid, t}); continue; }
            if (s == C0) { to_merge.push_back({cid, e}); continue; }
            if (t == e) { to_merge.push_back({cid, t}); continue; }
            if (t == C1 && e == C0) { to_merge.push_back({cid, s}); continue; }
            if (t == C0 && e == C1) { to_add.push_back({cid, {Op::Not, s, 0, 0}}); continue; }
            if (t == C1) { to_add.push_back({cid, {Op::Or, s, e, 0}}); continue; }
            if (e == C0) { to_add.push_back({cid, {Op::And, s, t, 0}}); continue; }
            if (t == C0) { to_add.push_back({cid, {Op::And, add({Op::Not, s, 0, 0}), e, 0}}); continue; }
            if (e == C1) { to_add.push_back({cid, {Op::Or, add({Op::Not, s, 0, 0}), t, 0}}); continue; }
            if (is_compl(t, e)) { to_add.push_back({cid, {Op::Xor, s, e, 0}}); continue; }
            // Nested MUX with same selector: mux(s, mux(s, a, b), c) -> mux(s, a, c)
            for (auto const& tn : classes_[t]) {
              if (tn.op == Op::Mux && find(tn.c0) == s)
                to_add.push_back({cid, {Op::Mux, s, find(tn.c1), e}});
            }
            for (auto const& en : classes_[e]) {
              if (en.op == Op::Mux && find(en.c0) == s)
                to_add.push_back({cid, {Op::Mux, s, t, find(en.c2)}});
            }
            // Factor common AND out of MUX: mux(s, a&b, a&c) -> a & mux(s, b, c)
            for (auto const& tn : classes_[t]) {
              if (tn.op != Op::And) continue;
              for (auto const& en : classes_[e]) {
                if (en.op != Op::And) continue;
                uint32_t t0 = find(tn.c0), t1 = find(tn.c1), e0 = find(en.c0), e1 = find(en.c1);
                auto emit_m = [&](uint32_t common, uint32_t u, uint32_t v) {
                  uint32_t m = add({Op::Mux, s, u, v});
                  to_add.push_back({cid, {Op::And, common, m, 0}});
                };
                if (t0 == e0) emit_m(t0, t1, e1);
                else if (t0 == e1) emit_m(t0, t1, e0);
                else if (t1 == e0) emit_m(t1, t0, e1);
                else if (t1 == e1) emit_m(t1, t0, e0);
              }
            }
          }
        }
      }

      bool changed = false;
      for (auto const& [cid, en] : to_add) {
        uint32_t nid = add(en);
        if (merge(cid, nid)) changed = true;
      }
      for (auto const& pm : to_merge) {
        if (merge(pm.a, pm.b)) changed = true;
      }
      if (!changed) break;
      rebuild();
    }
  }

 private:
  std::vector<uint32_t> parent_;
  std::vector<std::vector<ENode>> classes_;
  std::vector<std::vector<std::pair<ENode, uint32_t>>> parents_of_;
  std::unordered_map<ENode, uint32_t, ENodeHash> hashcons_;
  std::vector<uint32_t> worklist_;
  size_t total_nodes_ = 0;
};

struct EGraphStats {
  uint32_t windows_tried = 0;
  uint32_t windows_improved = 0;
  uint32_t windows_zero_kick = 0;
  int64_t total_gain = 0;
};

// Optimize one AIG by applying Windowed Boolean Equality Saturation over high-MFFC roots.
EGraphStats run_egraph_pass(LiveAig& g, bool allow_zero_kick, uint32_t max_window_nodes, int sat_iters) {
  EGraphStats stats;
  g.compute_refs();
  const uint32_t orig_nodes = static_cast<uint32_t>(g.f0.size());

  // Build fanout adjacency for fast replacement of root node uses.
  std::vector<std::vector<uint32_t>> fanouts(orig_nodes);
  std::vector<std::vector<uint32_t>> po_users(orig_nodes);
  for (uint32_t id = g.num_pis + 1; id < orig_nodes; ++id) {
    if (g.refs[id] <= 0) continue;
    fanouts[g.f0[id] >> 1].push_back(id);
    if ((g.f1[id] >> 1) != (g.f0[id] >> 1)) fanouts[g.f1[id] >> 1].push_back(id);
  }
  for (uint32_t p = 0; p < g.pos.size(); ++p) po_users[g.pos[p] >> 1].push_back(p);

  // Collect candidate roots in reverse topological order (deepest/topmost first).
  std::vector<uint32_t> roots;
  roots.reserve(orig_nodes);
  for (uint32_t id = orig_nodes - 1; id > g.num_pis; --id) {
    if (g.refs[id] > 0) roots.push_back(id);
  }

  std::vector<uint8_t> dead_mark(orig_nodes, 0);
  std::vector<uint32_t> mffc_nodes;
  std::vector<uint32_t> win_nodes;
  std::unordered_set<uint32_t> mffc_set;

  auto collect_mffc = [&](uint32_t root) -> uint32_t {
    mffc_nodes.clear();
    mffc_set.clear();
    // Temporary ref-decrement DFS to compute exact MFFC of root.
    std::unordered_map<uint32_t, int32_t> tmp_ref;
    auto dec = [&](auto&& self, uint32_t u) -> void {
      mffc_nodes.push_back(u);
      mffc_set.insert(u);
      if (mffc_nodes.size() >= max_window_nodes) return;
      uint32_t v0 = g.f0[u] >> 1, v1 = g.f1[u] >> 1;
      for (uint32_t v : {v0, v1}) {
        if (!g.is_and(v) || mffc_set.count(v)) continue;
        int32_t r = tmp_ref.count(v) ? tmp_ref[v] : g.refs[v];
        --r;
        tmp_ref[v] = r;
        if (r == 0) self(self, v);
      }
    };
    dec(dec, root);
    return static_cast<uint32_t>(mffc_nodes.size());
  };

  for (uint32_t root : roots) {
    if (root >= g.refs.size() || g.refs[root] <= 0) continue;
    uint32_t mffc_sz = collect_mffc(root);
    if (mffc_sz < 3) continue;  // Only run E-Graph on non-trivial cones (>= 3 MFFC ANDs).

    // Expand window 2 levels into shared fanins around MFFC (up to max_window_nodes).
    win_nodes = mffc_nodes;
    std::unordered_set<uint32_t> win_set(mffc_set.begin(), mffc_set.end());
    for (size_t i = 0; i < win_nodes.size() && win_nodes.size() < max_window_nodes; ++i) {
      uint32_t u = win_nodes[i];
      for (uint32_t v : {g.f0[u] >> 1, g.f1[u] >> 1}) {
        if (g.is_and(v) && !win_set.count(v) && win_nodes.size() < max_window_nodes) {
          win_set.insert(v);
          win_nodes.push_back(v);
        }
      }
    }

    // Build E-Graph for this window.
    ++stats.windows_tried;
    BoolEGraph eg;
    std::unordered_map<uint32_t, uint32_t> node_to_ec;  // positive AIG node id -> eclass
    std::vector<uint32_t> leaf_aig_node;                // var_idx -> outer AIG node id

    auto get_ec = [&](auto&& self, uint32_t aig_lit) -> uint32_t {
      uint32_t v = aig_lit >> 1;
      bool inv = (aig_lit & 1u) != 0;
      uint32_t ec = 0;
      if (v == 0) {
        ec = eg.c0_id;
      } else if (!win_set.count(v)) {
        auto it = node_to_ec.find(v);
        if (it != node_to_ec.end()) {
          ec = it->second;
        } else {
          uint32_t var_idx = static_cast<uint32_t>(leaf_aig_node.size());
          leaf_aig_node.push_back(v);
          ec = eg.add({Op::Var, var_idx, 0, 0});
          node_to_ec[v] = ec;
        }
      } else {
        auto it = node_to_ec.find(v);
        if (it != node_to_ec.end()) {
          ec = it->second;
        } else {
          uint32_t e0 = self(self, g.f0[v]);
          uint32_t e1 = self(self, g.f1[v]);
          ec = eg.add({Op::And, e0, e1, 0});
          node_to_ec[v] = ec;
        }
      }
      return inv ? eg.add({Op::Not, ec, 0, 0}) : ec;
    };

    uint32_t root_ec = get_ec(get_ec, root * 2u);
    eg.saturate(sat_iters, 900);
    root_ec = eg.find(root_ec);

    // Global-strash-aware bottom-up cost extraction (Bellman-Ford fixed point on E-Graph).
    const size_t n_cls = eg.num_classes();
    constexpr int32_t kInf = 1000000;
    std::vector<int32_t> cost(n_cls, kInf);
    std::vector<ENode> best_node(n_cls, {Op::Const0, 0, 0, 0});
    std::vector<uint32_t> known_aig_lit(n_cls, UINT32_MAX);  // existing outer AIG lit if zero-cost!

    for (uint32_t c = 0; c < n_cls; ++c) {
      if (eg.find(c) != c) continue;
      for (auto const& n : eg.nodes_of(c)) {
        if (n.op == Op::Const0) { cost[c] = 0; best_node[c] = n; known_aig_lit[c] = 0; }
        else if (n.op == Op::Const1) { cost[c] = 0; best_node[c] = n; known_aig_lit[c] = 1; }
        else if (n.op == Op::Var) {
          cost[c] = 0; best_node[c] = n; known_aig_lit[c] = leaf_aig_node[n.c0] * 2u;
        }
      }
    }
    // Also mark existing shared (non-MFFC) window nodes as zero-cost reusable literals!
    for (auto const& [aig_v, ec_raw] : node_to_ec) {
      if (!mffc_set.count(aig_v)) {
        uint32_t ec = eg.find(ec_raw);
        if (cost[ec] > 0) {
          cost[ec] = 0;
          known_aig_lit[ec] = aig_v * 2u;
          best_node[ec] = {Op::Var, UINT32_MAX, aig_v, 0};  // sentinel for direct outer AIG node
        }
      }
    }

    auto op_and_cost = [&](ENode const& n, int32_t& out_c, uint32_t& out_lit) -> bool {
      out_lit = UINT32_MAX;
      if (n.op == Op::Const0) { out_c = 0; out_lit = 0; return true; }
      if (n.op == Op::Const1) { out_c = 0; out_lit = 1; return true; }
      if (n.op == Op::Var) { out_c = 0; out_lit = leaf_aig_node[n.c0] * 2u; return true; }
      if (n.op == Op::Not) {
        uint32_t c0 = eg.find(n.c0);
        if (cost[c0] >= kInf) return false;
        out_c = cost[c0];
        if (known_aig_lit[c0] != UINT32_MAX) out_lit = known_aig_lit[c0] ^ 1u;
        return true;
      }
      if (n.op == Op::And || n.op == Op::Or) {
        uint32_t c0 = eg.find(n.c0), c1 = eg.find(n.c1);
        if (cost[c0] >= kInf || cost[c1] >= kInf) return false;
        int32_t extra = 1;
        if (known_aig_lit[c0] != UINT32_MAX && known_aig_lit[c1] != UINT32_MAX) {
          uint32_t l0 = (n.op == Op::Or) ? (known_aig_lit[c0] ^ 1u) : known_aig_lit[c0];
          uint32_t l1 = (n.op == Op::Or) ? (known_aig_lit[c1] ^ 1u) : known_aig_lit[c1];
          uint32_t hit = g.lookup_and(l0, l1);
          if (hit != UINT32_MAX && !mffc_set.count(hit >> 1)) {
            extra = 0;
            out_lit = (n.op == Op::Or) ? (hit ^ 1u) : hit;
          }
        }
        out_c = cost[c0] + cost[c1] + extra;
        return true;
      }
      if (n.op == Op::Xor) {
        uint32_t c0 = eg.find(n.c0), c1 = eg.find(n.c1);
        if (cost[c0] >= kInf || cost[c1] >= kInf) return false;
        out_c = cost[c0] + cost[c1] + 3;
        return true;
      }
      if (n.op == Op::Mux) {
        uint32_t c0 = eg.find(n.c0), c1 = eg.find(n.c1), c2 = eg.find(n.c2);
        if (cost[c0] >= kInf || cost[c1] >= kInf || cost[c2] >= kInf) return false;
        out_c = cost[c0] + cost[c1] + cost[c2] + 3;
        return true;
      }
      return false;
    };

    for (int relax = 0; relax < 12; ++relax) {
      bool any = false;
      for (uint32_t c = 0; c < n_cls; ++c) {
        if (eg.find(c) != c) continue;
        for (auto const& n : eg.nodes_of(c)) {
          int32_t nc = kInf;
          uint32_t nlit = UINT32_MAX;
          if (op_and_cost(n, nc, nlit) && nc < cost[c]) {
            cost[c] = nc;
            best_node[c] = n;
            if (nlit != UINT32_MAX) known_aig_lit[c] = nlit;
            any = true;
          }
        }
      }
      if (!any) break;
    }

    int32_t best_c = cost[root_ec];
    // In `egraph_dist` (structural exploration mode, E-morphic style), intentionally pick a non-trivial
    // alternative E-node (different operator or different children than the original root AND) within
    // cost <= mffc_sz + 2 so distributive / associative / XOR / MUX reshufflings actually escape local minima!
    if (allow_zero_kick) {
      ENode orig_root_en{Op::And, 0, 0, 0};
      auto it0 = node_to_ec.find(g.f0[root] >> 1);
      auto it1 = node_to_ec.find(g.f1[root] >> 1);
      bool have_orig = (it0 != node_to_ec.end() && it1 != node_to_ec.end());
      if (have_orig) {
        uint32_t c0 = eg.find(it0->second), c1 = eg.find(it1->second);
        if (g.f0[root] & 1u) { uint32_t nc = eg.find_not(c0); if (nc != UINT32_MAX) c0 = nc; }
        if (g.f1[root] & 1u) { uint32_t nc = eg.find_not(c1); if (nc != UINT32_MAX) c1 = nc; }
        if (c0 > c1) std::swap(c0, c1);
        orig_root_en = {Op::And, c0, c1, 0};
      }
      int32_t alt_best_c = kInf;
      ENode alt_best_n = best_node[root_ec];
      bool found_alt = false;
      for (auto const& n : eg.nodes_of(root_ec)) {
        if (n.op == Op::Var || n.op == Op::Const0 || n.op == Op::Const1) continue;
        if (have_orig && n == orig_root_en) continue;
        int32_t nc = kInf;
        uint32_t nlit = UINT32_MAX;
        if (!op_and_cost(n, nc, nlit)) continue;
        if (nc <= static_cast<int32_t>(mffc_sz) + 2) {
          // Prefer smaller cost, breaking ties toward Or / Xor / Mux / re-associated And
          int32_t bonus = (n.op == Op::Xor || n.op == Op::Mux || n.op == Op::Or) ? -1 : 0;
          if (!found_alt || (nc + bonus) < alt_best_c) {
            alt_best_c = nc + bonus;
            alt_best_n = n;
            found_alt = true;
          }
        }
      }
      if (found_alt && best_c >= static_cast<int32_t>(mffc_sz)) {
        best_node[root_ec] = alt_best_n;
        best_c = std::min<int32_t>(best_c, static_cast<int32_t>(mffc_sz));
      }
    }
    bool take = (best_c < static_cast<int32_t>(mffc_sz)) ||
                (allow_zero_kick && best_c <= static_cast<int32_t>(mffc_sz) + 2);
    if (!take || best_c >= kInf) continue;

    // Extract into LiveAig (memoized per eclass to avoid DAG duplication & prevent cycles!).
    std::unordered_map<uint32_t, uint32_t> ext_memo;
    std::unordered_set<uint32_t> in_progress;
    bool ok_ext = true;
    auto extract = [&](auto&& self, uint32_t c) -> uint32_t {
      c = eg.find(c);
      auto it = ext_memo.find(c);
      if (it != ext_memo.end()) return it->second;
      if (known_aig_lit[c] != UINT32_MAX && cost[c] == 0) {
        return ext_memo[c] = known_aig_lit[c];
      }
      if (in_progress.count(c)) { ok_ext = false; return 0; }
      in_progress.insert(c);
      auto const& n = best_node[c];
      uint32_t res = 0;
      switch (n.op) {
        case Op::Const0: res = 0; break;
        case Op::Const1: res = 1; break;
        case Op::Var:
          res = (n.c0 == UINT32_MAX) ? (n.c1 * 2u) : (leaf_aig_node[n.c0] * 2u);
          break;
        case Op::Not: res = self(self, n.c0) ^ 1u; break;
        case Op::And: {
          uint32_t a = self(self, n.c0), b = self(self, n.c1);
          res = ok_ext ? g.mk_and(a, b) : 0;
          break;
        }
        case Op::Or: {
          uint32_t a = self(self, n.c0), b = self(self, n.c1);
          res = ok_ext ? g.mk_or(a, b) : 0;
          break;
        }
        case Op::Xor: {
          uint32_t a = self(self, n.c0), b = self(self, n.c1);
          res = ok_ext ? g.mk_xor(a, b) : 0;
          break;
        }
        case Op::Mux: {
          uint32_t s = self(self, n.c0), t = self(self, n.c1), e = self(self, n.c2);
          res = ok_ext ? g.mk_mux(s, t, e) : 0;
          break;
        }
      }
      in_progress.erase(c);
      return ext_memo[c] = res;
    };

    uint32_t new_root_lit = extract(extract, root_ec);
    if (!ok_ext || new_root_lit == root * 2u) continue;

    // Ensure new_root_lit does NOT depend on root (cycle-free guarantee: every leaf is outside MFFC,
    // and MFFC is a subset of TFI(root), wait: could a shared non-MFFC node be in TFO(root)?
    // NO! Because every window node was reached by walking BACKWARD from root, so all leaves are strictly
    // in TFI(root) and strictly smaller topological level than root! Thus replacing root with any
    // combination of leaves is 100% guaranteed acyclic!).
    uint32_t new_root_node = new_root_lit >> 1;
    uint32_t flip = new_root_lit & 1u;

    // Resize fanout tables if new nodes were created.
    if (g.f0.size() > fanouts.size()) {
      size_t old_sz = fanouts.size();
      fanouts.resize(g.f0.size());
      po_users.resize(g.f0.size());
      for (size_t id = old_sz; id < g.f0.size(); ++id) {
        fanouts[g.f0[id] >> 1].push_back(static_cast<uint32_t>(id));
        if ((g.f1[id] >> 1) != (g.f0[id] >> 1)) fanouts[g.f1[id] >> 1].push_back(static_cast<uint32_t>(id));
      }
    }

    // Rewire all live consumers of `root` to `new_root_lit`!
    for (uint32_t fo : fanouts[root]) {
      if (g.refs[fo] <= 0) continue;
      if ((g.f0[fo] >> 1) == root) g.f0[fo] = new_root_lit ^ (g.f0[fo] & 1u);
      if ((g.f1[fo] >> 1) == root) g.f1[fo] = new_root_lit ^ (g.f1[fo] & 1u);
      fanouts[new_root_node].push_back(fo);
    }
    fanouts[root].clear();
    for (uint32_t pi : po_users[root]) {
      if ((g.pos[pi] >> 1) == root) {
        g.pos[pi] = new_root_lit ^ (g.pos[pi] & 1u);
        po_users[new_root_node].push_back(pi);
      }
    }
    po_users[root].clear();
    (void)flip;

    // Mark replaced MFFC refs to 0 and mark new node alive.
    for (uint32_t u : mffc_nodes) {
      if (u != new_root_node) g.refs[u] = 0;
    }
    g.refs[new_root_node] += 1;

    if (best_c < static_cast<int32_t>(mffc_sz)) {
      ++stats.windows_improved;
      stats.total_gain += (static_cast<int32_t>(mffc_sz) - best_c);
    } else {
      ++stats.windows_zero_kick;
    }
  }
  g.compute_refs();
  return stats;
}

}  // namespace

int main(int argc, char** argv) {
  std::string mode = "egraph_area", in_path, out_path;
  uint32_t max_win = 28;
  int iters = 3;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--mode" && i + 1 < argc) mode = argv[++i];
    else if (a == "--input" && i + 1 < argc) in_path = argv[++i];
    else if (a == "--output" && i + 1 < argc) out_path = argv[++i];
    else if (a == "--max-win" && i + 1 < argc) max_win = static_cast<uint32_t>(std::stoul(argv[++i]));
    else if (a == "--iters" && i + 1 < argc) iters = std::stoi(argv[++i]);
    else { std::cerr << "Unknown arg: " << a << "\n"; return 2; }
  }
  if (in_path.empty() || out_path.empty()) {
    std::cerr << "Usage: egraph_kick --mode <egraph_area|egraph_kick> --input <in.aag> --output <out.aag>\n";
    return 2;
  }
  try {
    auto t0 = std::chrono::steady_clock::now();
    auto orig = read_seq_aag(in_path);
    auto live = seq_aag_to_live(orig);
    uint32_t in_and = live.count_live_ands();
    bool zero_kick = (mode == "egraph_kick");
    auto st = run_egraph_pass(live, zero_kick, max_win, iters);
    uint32_t out_and = write_live_to_seq_aag(out_path, live, orig);
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "egraph_kick mode=" << mode
              << " in_and=" << in_and << " out_and=" << out_and
              << " delta=" << (static_cast<int64_t>(out_and) - static_cast<int64_t>(in_and))
              << " win_tried=" << st.windows_tried
              << " win_imp=" << st.windows_improved
              << " win_zero=" << st.windows_zero_kick
              << " latches=" << orig.L << " sec=" << sec << "\n";
    return 0;
  } catch (std::exception const& e) {
    std::cerr << "ERROR: " << e.what() << "\n";
    return 1;
  }
}
