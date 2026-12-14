// Orthogonal EPFL mockturtle structural kick tool for sequential ASCII AIGER (.aag).
// Preserves exact combinational boundary (PI order, PO order, Latch (Q, D, init) & symbols).
// Modes:
//   xag_npn   : 4-LUT -> XAG exact 4-NPN -> cut_rewriting + xag_resub -> AIG
//   xmg_npn   : 4-LUT -> XMG exact 4-NPN -> xmg_algebraic + cut_rewriting + xmg_resub -> AIG
//   mig_alg   : 4-LUT -> MIG exact 4-NPN -> mig_algebraic + cut_rewriting + mig_resub2 -> AIG
//   win_exact : AIG exact 4-NPN cut_rewriting + bi-decomposition refactoring + window_rewriting

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <mockturtle/algorithms/cleanup.hpp>
#include <mockturtle/algorithms/collapse_mapped.hpp>
#include <mockturtle/algorithms/cut_rewriting.hpp>
#include <mockturtle/algorithms/lut_mapping.hpp>
#include <mockturtle/algorithms/mig_algebraic_rewriting.hpp>
#include <mockturtle/algorithms/mig_resub.hpp>
#include <mockturtle/algorithms/node_resynthesis.hpp>
#include <mockturtle/algorithms/node_resynthesis/bidecomposition.hpp>
#include <mockturtle/algorithms/node_resynthesis/mig_npn.hpp>
#include <mockturtle/algorithms/node_resynthesis/xag_npn.hpp>
#include <mockturtle/algorithms/node_resynthesis/xmg_npn.hpp>
#include <mockturtle/algorithms/refactoring.hpp>
#include <mockturtle/algorithms/window_rewriting.hpp>
#include <mockturtle/algorithms/xag_resub.hpp>
#include <mockturtle/algorithms/xmg_algebraic_rewriting.hpp>
#include <mockturtle/algorithms/xmg_resub.hpp>
#include <mockturtle/networks/aig.hpp>
#include <mockturtle/networks/klut.hpp>
#include <mockturtle/networks/mig.hpp>
#include <mockturtle/networks/xag.hpp>
#include <mockturtle/networks/xmg.hpp>
#include <mockturtle/utils/node_map.hpp>
#include <mockturtle/views/depth_view.hpp>
#include <mockturtle/views/fanout_view.hpp>
#include <mockturtle/views/mapping_view.hpp>
#include <mockturtle/views/topo_view.hpp>

using namespace mockturtle;

namespace {

struct SeqAagData {
  uint32_t M = 0, I = 0, L = 0, O = 0, A = 0;
  std::vector<uint32_t> pi_lits;
  struct Latch {
    uint32_t q_lit = 0;
    uint32_t d_lit = 0;
    std::string init_token;  // optional third token ("0", "1", or q_lit)
  };
  std::vector<Latch> latches;
  std::vector<uint32_t> po_lits;
  struct AndGate {
    uint32_t lhs = 0, rhs0 = 0, rhs1 = 0;
  };
  std::vector<AndGate> ands;
  std::vector<std::string> trailing_lines;
};

SeqAagData read_seq_aag_file(std::string const& path) {
  std::ifstream in(path);
  if (!in) {
    throw std::runtime_error("Cannot open input .aag: " + path);
  }
  SeqAagData d;
  std::string line;
  auto next_nonempty = [&](std::string& out) -> bool {
    while (std::getline(in, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (!line.empty()) {
        out = line;
        return true;
      }
    }
    return false;
  };

  if (!next_nonempty(line)) {
    throw std::runtime_error("Empty .aag file");
  }
  {
    std::istringstream iss(line);
    std::string tag;
    if (!(iss >> tag >> d.M >> d.I >> d.L >> d.O >> d.A) || tag != "aag") {
      throw std::runtime_error("Invalid .aag header: " + line);
    }
  }

  d.pi_lits.reserve(d.I);
  for (uint32_t i = 0; i < d.I; ++i) {
    if (!next_nonempty(line)) throw std::runtime_error("Truncated PI section");
    d.pi_lits.push_back(static_cast<uint32_t>(std::stoul(line)));
  }

  d.latches.reserve(d.L);
  for (uint32_t i = 0; i < d.L; ++i) {
    if (!next_nonempty(line)) throw std::runtime_error("Truncated latch section");
    std::istringstream iss(line);
    SeqAagData::Latch lat;
    if (!(iss >> lat.q_lit >> lat.d_lit)) {
      throw std::runtime_error("Invalid latch line: " + line);
    }
    iss >> lat.init_token;
    d.latches.push_back(std::move(lat));
  }

  d.po_lits.reserve(d.O);
  for (uint32_t i = 0; i < d.O; ++i) {
    if (!next_nonempty(line)) throw std::runtime_error("Truncated PO section");
    d.po_lits.push_back(static_cast<uint32_t>(std::stoul(line)));
  }

  d.ands.reserve(d.A);
  for (uint32_t i = 0; i < d.A; ++i) {
    if (!next_nonempty(line)) throw std::runtime_error("Truncated AND section");
    std::istringstream iss(line);
    SeqAagData::AndGate g;
    if (!(iss >> g.lhs >> g.rhs0 >> g.rhs1)) {
      throw std::runtime_error("Invalid AND line: " + line);
    }
    d.ands.push_back(g);
  }

  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    d.trailing_lines.push_back(line);
  }
  return d;
}

aig_network seq_aag_to_aig(SeqAagData const& d) {
  aig_network aig;
  const uint32_t max_var = d.M;
  std::vector<aig_network::signal> var_sig(max_var + 1);
  std::vector<uint8_t> has_sig(max_var + 1, 0);

  var_sig[0] = aig.get_constant(false);
  has_sig[0] = 1;

  for (uint32_t lit : d.pi_lits) {
    uint32_t v = lit >> 1;
    var_sig[v] = aig.create_pi();
    has_sig[v] = 1;
  }
  for (auto const& lat : d.latches) {
    uint32_t v = lat.q_lit >> 1;
    var_sig[v] = aig.create_pi();
    has_sig[v] = 1;
  }

  std::vector<int32_t> and_idx(max_var + 1, -1);
  for (size_t i = 0; i < d.ands.size(); ++i) {
    and_idx[d.ands[i].lhs >> 1] = static_cast<int32_t>(i);
  }

  auto resolve_lit = [&](uint32_t lit) -> aig_network::signal {
    uint32_t root_v = lit >> 1;
    if (!has_sig[root_v]) {
      // Iterative DFS to safely handle arbitrary topological order without stack overflow.
      std::vector<std::pair<uint32_t, bool>> stk;
      stk.push_back({root_v, false});
      while (!stk.empty()) {
        auto [v, expanded] = stk.back();
        stk.pop_back();
        if (has_sig[v]) continue;
        int32_t idx = and_idx[v];
        if (idx < 0) {
          throw std::runtime_error("Undefined AIGER variable: " + std::to_string(v));
        }
        auto const& g = d.ands[idx];
        uint32_t v0 = g.rhs0 >> 1;
        uint32_t v1 = g.rhs1 >> 1;
        if (expanded) {
          auto s0 = (g.rhs0 & 1u) ? !var_sig[v0] : var_sig[v0];
          auto s1 = (g.rhs1 & 1u) ? !var_sig[v1] : var_sig[v1];
          var_sig[v] = aig.create_and(s0, s1);
          has_sig[v] = 1;
        } else {
          stk.push_back({v, true});
          if (!has_sig[v1]) stk.push_back({v1, false});
          if (!has_sig[v0]) stk.push_back({v0, false});
        }
      }
    }
    return (lit & 1u) ? !var_sig[root_v] : var_sig[root_v];
  };

  for (uint32_t po_lit : d.po_lits) {
    aig.create_po(resolve_lit(po_lit));
  }
  for (auto const& lat : d.latches) {
    aig.create_po(resolve_lit(lat.d_lit));
  }
  return aig;
}

uint32_t write_seq_aag_file(std::string const& path, aig_network const& raw_aig, SeqAagData const& orig) {
  aig_network aig = cleanup_dangling(raw_aig);
  if (aig.num_pis() != orig.I + orig.L || aig.num_pos() != orig.O + orig.L) {
    throw std::runtime_error("Boundary mismatch on write_seq_aag_file");
  }

  node_map<uint32_t, aig_network> node_to_lit(aig, 0u);
  node_to_lit[aig.get_node(aig.get_constant(false))] = 0u;

  uint32_t next_var = 1;
  aig.foreach_pi([&](auto const& n) {
    node_to_lit[n] = next_var * 2u;
    ++next_var;
  });

  struct OutAnd {
    uint32_t lhs, r0, r1;
  };
  std::vector<OutAnd> out_ands;
  out_ands.reserve(aig.num_gates());

  topo_view<aig_network> topo(aig);
  topo.foreach_gate([&](auto const& n) {
    uint32_t fanins[2];
    uint32_t fi = 0;
    aig.foreach_fanin(n, [&](auto const& f) {
      uint32_t base = node_to_lit[aig.get_node(f)];
      fanins[fi++] = base ^ (aig.is_complemented(f) ? 1u : 0u);
    });
    if (fanins[0] < fanins[1]) std::swap(fanins[0], fanins[1]);
    uint32_t lhs = next_var * 2u;
    ++next_var;
    node_to_lit[n] = lhs;
    out_ands.push_back({lhs, fanins[0], fanins[1]});
  });

  const uint32_t A_new = static_cast<uint32_t>(out_ands.size());
  const uint32_t M_new = orig.I + orig.L + A_new;

  std::vector<uint32_t> all_po_lits;
  all_po_lits.reserve(orig.O + orig.L);
  aig.foreach_po([&](auto const& f) {
    uint32_t base = node_to_lit[aig.get_node(f)];
    all_po_lits.push_back(base ^ (aig.is_complemented(f) ? 1u : 0u));
  });

  std::ofstream out(path);
  if (!out) {
    throw std::runtime_error("Cannot open output .aag: " + path);
  }
  out << "aag " << M_new << ' ' << orig.I << ' ' << orig.L << ' ' << orig.O << ' ' << A_new << '\n';
  for (uint32_t i = 0; i < orig.I; ++i) {
    out << (2u * (i + 1u)) << '\n';
  }
  for (uint32_t l = 0; l < orig.L; ++l) {
    uint32_t q_lit = 2u * (orig.I + l + 1u);
    uint32_t d_lit = all_po_lits[orig.O + l];
    out << q_lit << ' ' << d_lit;
    if (!orig.latches[l].init_token.empty()) {
      // Preserve explicit reset value ("0" or "1"); remap self-reset (uninitialized) if used.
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
  for (uint32_t o = 0; o < orig.O; ++o) {
    out << all_po_lits[o] << '\n';
  }
  for (auto const& g : out_ands) {
    out << g.lhs << ' ' << g.r0 << ' ' << g.r1 << '\n';
  }
  for (auto const& tl : orig.trailing_lines) {
    out << tl << '\n';
  }
  return A_new;
}

klut_network map_to_4lut(aig_network const& aig) {
  mapping_view<aig_network, true> mapped(aig);
  lut_mapping_params ps;
  ps.cut_enumeration_ps.cut_size = 4;
  ps.cut_enumeration_ps.cut_limit = 12;
  ps.rounds = 2;
  ps.rounds_ela = 1;
  lut_mapping<decltype(mapped), true>(mapped, ps);
  return *collapse_mapped_network<klut_network>(mapped);
}

aig_network xag_to_aig(xag_network const& xag) {
  aig_network aig;
  node_map<aig_network::signal, xag_network> map(xag);
  map[xag.get_constant(false)] = aig.get_constant(false);
  xag.foreach_pi([&](auto const& n) { map[n] = aig.create_pi(); });
  topo_view<xag_network> topo(xag);
  topo.foreach_gate([&](auto const& n) {
    std::vector<aig_network::signal> ch;
    xag.foreach_fanin(n, [&](auto const& f) {
      auto s = map[xag.get_node(f)];
      ch.push_back(xag.is_complemented(f) ? !s : s);
    });
    if (xag.is_xor(n)) {
      map[n] = aig.create_xor(ch[0], ch[1]);
    } else {
      map[n] = aig.create_and(ch[0], ch[1]);
    }
  });
  xag.foreach_po([&](auto const& f) {
    auto s = map[xag.get_node(f)];
    aig.create_po(xag.is_complemented(f) ? !s : s);
  });
  return cleanup_dangling(aig);
}

aig_network mig_to_aig(mig_network const& mig) {
  aig_network aig;
  node_map<aig_network::signal, mig_network> map(mig);
  map[mig.get_constant(false)] = aig.get_constant(false);
  mig.foreach_pi([&](auto const& n) { map[n] = aig.create_pi(); });
  topo_view<mig_network> topo(mig);
  topo.foreach_gate([&](auto const& n) {
    std::vector<aig_network::signal> ch;
    mig.foreach_fanin(n, [&](auto const& f) {
      auto s = map[mig.get_node(f)];
      ch.push_back(mig.is_complemented(f) ? !s : s);
    });
    map[n] = aig.create_maj(ch[0], ch[1], ch[2]);
  });
  mig.foreach_po([&](auto const& f) {
    auto s = map[mig.get_node(f)];
    aig.create_po(mig.is_complemented(f) ? !s : s);
  });
  return cleanup_dangling(aig);
}

aig_network xmg_to_aig(xmg_network const& xmg) {
  aig_network aig;
  node_map<aig_network::signal, xmg_network> map(xmg);
  map[xmg.get_constant(false)] = aig.get_constant(false);
  xmg.foreach_pi([&](auto const& n) { map[n] = aig.create_pi(); });
  topo_view<xmg_network> topo(xmg);
  topo.foreach_gate([&](auto const& n) {
    std::vector<aig_network::signal> ch;
    xmg.foreach_fanin(n, [&](auto const& f) {
      auto s = map[xmg.get_node(f)];
      ch.push_back(xmg.is_complemented(f) ? !s : s);
    });
    if (xmg.is_xor3(n)) {
      map[n] = aig.create_xor3(ch[0], ch[1], ch[2]);
    } else {
      map[n] = aig.create_maj(ch[0], ch[1], ch[2]);
    }
  });
  xmg.foreach_po([&](auto const& f) {
    auto s = map[xmg.get_node(f)];
    aig.create_po(xmg.is_complemented(f) ? !s : s);
  });
  return cleanup_dangling(aig);
}

template <class DestNtk>
DestNtk aig_to_direct(aig_network const& aig) {
  DestNtk dst;
  node_map<typename DestNtk::signal, aig_network> map(aig);
  map[aig.get_constant(false)] = dst.get_constant(false);
  aig.foreach_pi([&](auto const& n) { map[n] = dst.create_pi(); });
  topo_view<aig_network> topo(aig);
  topo.foreach_gate([&](auto const& n) {
    typename DestNtk::signal ch[2];
    uint32_t fi = 0;
    aig.foreach_fanin(n, [&](auto const& f) {
      auto s = map[aig.get_node(f)];
      ch[fi++] = aig.is_complemented(f) ? !s : s;
    });
    map[n] = dst.create_and(ch[0], ch[1]);
  });
  aig.foreach_po([&](auto const& f) {
    auto s = map[aig.get_node(f)];
    dst.create_po(aig.is_complemented(f) ? !s : s);
  });
  return cleanup_dangling(dst);
}

aig_network run_xag_npn(aig_network const& in_aig) {
  auto xag = aig_to_direct<xag_network>(in_aig);
  xag_npn_resynthesis<xag_network, xag_network, xag_npn_db_kind::xag_complete> resyn;

  cut_rewriting_params cps;
  cps.cut_enumeration_ps.cut_size = 4;
  cps.cut_enumeration_ps.cut_limit = 12;
  cps.allow_zero_gain = true;
  cut_rewriting_with_compatibility_graph(xag, resyn, cps);
  xag = cleanup_dangling(xag);

  resubstitution_params rps;
  rps.max_pis = 8;
  rps.max_divisors = 150;
  rps.max_inserts = 2;
  {
    fanout_view<xag_network> fxag(xag);
    depth_view<fanout_view<xag_network>> dfxag(fxag);
    xag_resubstitution(dfxag, rps);
  }
  xag = cleanup_dangling(xag);

  cps.allow_zero_gain = false;
  cut_rewriting_with_compatibility_graph(xag, resyn, cps);
  xag = cleanup_dangling(xag);

  return xag_to_aig(xag);
}

aig_network run_xmg_npn(aig_network const& in_aig) {
  auto xmg = aig_to_direct<xmg_network>(in_aig);
  xmg_npn_resynthesis resyn;

  cut_rewriting_params cps;
  cps.cut_enumeration_ps.cut_size = 4;
  cps.cut_enumeration_ps.cut_limit = 12;
  cps.allow_zero_gain = true;
  cut_rewriting_with_compatibility_graph(xmg, resyn, cps);
  xmg = cleanup_dangling(xmg);

  {
    depth_view<xmg_network> dxmg(xmg);
    xmg_algebraic_depth_rewriting_params aps;
    aps.strategy = xmg_algebraic_depth_rewriting_params::selective;
    aps.allow_area_increase = false;
    xmg_algebraic_depth_rewriting(dxmg, aps);
  }
  xmg = cleanup_dangling(xmg);

  resubstitution_params rps;
  rps.max_pis = 8;
  rps.max_divisors = 150;
  rps.max_inserts = 2;
  {
    fanout_view<xmg_network> fxmg(xmg);
    depth_view<fanout_view<xmg_network>> dfxmg(fxmg);
    xmg_resubstitution(dfxmg, rps);
  }
  xmg = cleanup_dangling(xmg);

  cps.allow_zero_gain = false;
  cut_rewriting_with_compatibility_graph(xmg, resyn, cps);
  xmg = cleanup_dangling(xmg);

  return xmg_to_aig(xmg);
}

aig_network run_mig_alg(aig_network const& in_aig) {
  auto mig = aig_to_direct<mig_network>(in_aig);
  mig_npn_resynthesis resyn(false);

  cut_rewriting_params cps;
  cps.cut_enumeration_ps.cut_size = 4;
  cps.cut_enumeration_ps.cut_limit = 8;
  cps.allow_zero_gain = true;
  cut_rewriting_with_compatibility_graph(mig, resyn, cps);
  mig = cleanup_dangling(mig);

  {
    depth_view<mig_network> dmig(mig);
    mig_algebraic_depth_rewriting_params aps;
    aps.strategy = mig_algebraic_depth_rewriting_params::selective;
    aps.allow_area_increase = false;
    mig_algebraic_depth_rewriting(dmig, aps);
  }
  mig = cleanup_dangling(mig);

  resubstitution_params rps;
  rps.max_pis = 8;
  rps.max_divisors = 80;
  rps.max_inserts = 2;
  {
    fanout_view<mig_network> fmig(mig);
    depth_view<fanout_view<mig_network>> dfmig(fmig);
    mig_resubstitution2(dfmig, rps);
  }
  mig = cleanup_dangling(mig);

  cps.allow_zero_gain = false;
  cut_rewriting_with_compatibility_graph(mig, resyn, cps);
  mig = cleanup_dangling(mig);

  return mig_to_aig(mig);
}

aig_network run_win_exact(aig_network aig) {
  xag_npn_resynthesis<aig_network, xag_network, xag_npn_db_kind::aig_complete> npn_resyn;
  cut_rewriting_params cps;
  cps.cut_enumeration_ps.cut_size = 4;
  cps.cut_enumeration_ps.cut_limit = 12;
  cps.allow_zero_gain = true;
  cut_rewriting_with_compatibility_graph(aig, npn_resyn, cps);
  aig = cleanup_dangling(aig);

  bidecomposition_resynthesis<aig_network> bd_resyn;
  refactoring_params rfps;
  rfps.max_pis = 6;
  rfps.allow_zero_gain = true;
  rfps.use_reconvergence_cut = true;
  rfps.use_dont_cares = false;
  refactoring(aig, bd_resyn, rfps);
  aig = cleanup_dangling(aig);

  window_rewriting_params wps;
  wps.cut_size = 6;
  wps.num_levels = 5;
  wps.max_num_divs = 100;
  wps.level_update_strategy = window_rewriting_params::eager;
  wps.use_dont_cares = false;
  window_rewriting(aig, wps);
  aig = cleanup_dangling(aig);

  cps.allow_zero_gain = false;
  cut_rewriting_with_compatibility_graph(aig, npn_resyn, cps);
  aig = cleanup_dangling(aig);

  return aig;
}

}  // namespace

int main(int argc, char** argv) {
  std::string mode, in_path, out_path;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--mode" && i + 1 < argc) mode = argv[++i];
    else if (arg == "--input" && i + 1 < argc) in_path = argv[++i];
    else if (arg == "--output" && i + 1 < argc) out_path = argv[++i];
    else {
      std::cerr << "Unknown argument: " << arg << "\n";
      return 2;
    }
  }
  if (mode.empty() || in_path.empty() || out_path.empty()) {
    std::cerr << "Usage: mockturtle_kick --mode <xag_npn|xmg_npn|mig_alg|win_exact> --input <in.aag> --output <out.aag>\n";
    return 2;
  }

  try {
    auto t0 = std::chrono::steady_clock::now();
    auto orig = read_seq_aag_file(in_path);
    auto aig = seq_aag_to_aig(orig);
    uint32_t in_and = aig.num_gates();

    aig_network out_aig;
    if (mode == "xag_npn") {
      out_aig = run_xag_npn(aig);
    } else if (mode == "xmg_npn") {
      out_aig = run_xmg_npn(aig);
    } else if (mode == "mig_alg") {
      out_aig = run_mig_alg(aig);
    } else if (mode == "win_exact") {
      out_aig = run_win_exact(std::move(aig));
    } else {
      std::cerr << "Unknown mode: " << mode << "\n";
      return 2;
    }

    uint32_t out_and = write_seq_aag_file(out_path, out_aig, orig);
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << "mockturtle_kick mode=" << mode
              << " in_and=" << in_and
              << " out_and=" << out_and
              << " delta=" << (static_cast<int64_t>(out_and) - static_cast<int64_t>(in_and))
              << " latches=" << orig.L
              << " sec=" << sec << "\n";
    return 0;
  } catch (std::exception const& e) {
    std::cerr << "ERROR: " << e.what() << "\n";
    return 1;
  }
}
