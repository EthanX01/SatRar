#!/usr/bin/env python3
"""Stage 9 — Adaptive, Diversity-Aware & SAT-Guided Window LNS SatRAR Pipeline (9A-9H).

Implements the full Stage 9 architecture while preserving all AGENTS.md invariants:
  - 9A: Immutable Snapshot Archive (SHA-256 content-addressed snapshots; never aliases mutable best.aig)
        + strict local_delta vs global_delta telemetry.
  - 9B: Adaptive SatRAR Budget Scheduling (per-operator EMA Q_i = 0.7*Q_i + 0.3*(dAND/dt),
        diminishing-returns cooldown, full harvest only on Gen 1 RRR and global-best Choice/Window).
  - 9C: Node-ID-Invariant Structural Fingerprinting (`aig_window fingerprint`) + 14-slot Stratified
        Diversity Archive (Area=3, Depth=2, Structural=4, Escape=3, Recent=2) + scale-adaptive
        parent selection scoring Area, Depth, and min-Jaccard structural distance.
  - 9D: 5-View Choice Network (K4, F2, F3, DCH, if4_mfs2) + 6-LUT ODC Escape (`odc_k6`, `odc_k4`)
        with non-monotonic acceptance (+2.5%) strictly isolated into Escape Elite.
  - 9E: Sequential-Safe Convex Window LNS (`aig_window extract/stitch`) with Shifted Windows
        (shift=0.0 / 0.5), local `&cec`, global `&cec`, and global cleanup.
  - 9F: SAT-Guided Adaptive Window Selection (`satrar_v2 --dump-hotspots` -> `aig_window --mode sat-guided`
        optimizing S(W) = 0.35*M(W) + 0.30*R(W) + 0.25*P(W) - 0.20*B(W)).
  - 9G: SAT-Generated Choice Parents (parallel diverse Gate-Native SatRAR paths injected into Archive).
  - 9H: UCB1 Adaptive Operator Portfolio Scheduler + Dual Pareto Archive (Min-Area + Depth-Guarded)
        + Fail-Closed Independent Golden `&cec` against original `.bench`.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import dataclasses
import hashlib
import json
import math
import os
import platform
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "satrar-circuit-v2/scripts"))
from abc_aig_extreme_sweep import aig_to_aag

FAST_COLLAPSE = "&dc2; &resub -K 12 -N 2 -l; &dc2"
DEEP_POLISH = "&fraig; &dc2; &dc3; &resub -K 12 -N 2 -l; &dc2; &dch -f; &dc2; &resub -K 16 -N 3 -l; &dc2"
LIGHT_CLEANUP = "&fraig; &dc2; &resub -K 12 -N 2 -l; &dc2; &dch -f; &dc2"

DEFAULT_CASES = [
    {
        "name": "b17",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
        "abc_extreme_aag": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b17_20261209/b17_abc_extreme_19701.aag",
        "cont_aag": ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214/b17/b17_stage8i_best.aag",
        "budget_s": 900,      # 15 min
        "srar_full_s": 32,
        "srar_fast_s": 12,
        "rrr_cap_s": 45,
        "rrr_K": 2500,
        "rrr_L": 500,
        "win_size": 9000,
        "max_parents": 10,
        "final_reserve_s": 30,
    },
    {
        "name": "b18",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
        "abc_extreme_aag": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b18_abc_extreme_55479.aag",
        "cont_aag": ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214/b18/b18_stage8i_best.aag",
        "budget_s": 1500,     # 25 min
        "srar_full_s": 48,
        "srar_fast_s": 16,
        "rrr_cap_s": 75,
        "rrr_K": 3500,
        "rrr_L": 700,
        "win_size": 11500,
        "max_parents": 12,
        "final_reserve_s": 65,
    },
    {
        "name": "b19",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
        "abc_extreme_aag": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b19_abc_extreme_112254.aag",
        "cont_aag": ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214/b19/b19_stage8i_best.aag",
        "budget_s": 2100,     # 35 min
        "srar_full_s": 60,
        "srar_fast_s": 18,
        "rrr_cap_s": 95,
        "rrr_K": 4000,
        "rrr_L": 800,
        "win_size": 11500,
        "max_parents": 14,
        "final_reserve_s": 140,
    },
]

# 9D: Expanded Escape & Kick Slate including 6-LUT / 4-LUT ODC Optimization
ESCAPE_KICKS = [
    {
        "name": "odc_k6",
        "kind": "abc",
        "is_escape": True,
        "tol": 1.025,
        "cmd": "&put; if -K 6 -g; strash; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; strash; dc2; &get; &fraig; &dc2",
    },
    {
        "name": "odc_k4",
        "kind": "abc",
        "is_escape": True,
        "tol": 1.020,
        "cmd": "&put; if -K 4 -a -F 2; mfs2 -W 6 -M 1200 -L 200 -e -d; strash; dc2; &get; &fraig; &dc2",
    },
    {"name": "egraph_dist",    "kind": "egraph", "mode": "egraph_kick", "is_escape": True, "tol": 1.025},
    {"name": "mt_win_exact",   "kind": "mt",     "mode": "win_exact",   "is_escape": True, "tol": 1.020},
    {"name": "mt_xag_npn",     "kind": "mt",     "mode": "xag_npn",     "is_escape": True, "tol": 1.025},
    {
        "name": "if4_sop_fx",
        "kind": "abc",
        "is_escape": False,
        "tol": 1.015,
        "cmd": "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2",
    },
]

# 9D: True Choice-Preserving Multi-View Mapping Extractors (K4, F2, F3, MFS2, IFG4)
# Note: Never run `dch` right after `fraig_restore` (it overwrites stored choices); run `dch; dc2` AFTER `strash`!
CHOICE_VIEWS = [
    ("K4",   f"fraig_restore; if -K 4 -a; strash; dc2; dch; dc2; &get; {DEEP_POLISH}"),
    ("F2",   f"fraig_restore; if -K 4 -a -F 2; strash; dc2; dch; dc2; &get; {DEEP_POLISH}"),
    ("F3",   f"fraig_restore; if -K 4 -a -F 3; strash; dc2; dch; dc2; &get; {DEEP_POLISH}"),
    ("MFS2", f"fraig_restore; if -K 4 -a -F 2; mfs2 -W 6 -M 1000 -L 200 -e -d; strash; dc2; dch; dc2; &get; {DEEP_POLISH}"),
    ("IFG4", f"fraig_restore; if -g -K 4; strash; dc2; dch; dc2; &get; {DEEP_POLISH}"),
]


def file_sha256(p: Path) -> str:
    return hashlib.sha256(p.read_bytes()).hexdigest()


def aag_to_aig(aag_path: Path, aig_path: Path) -> dict[str, int]:
    lines = [l.strip() for l in aag_path.read_text(encoding="ascii").splitlines() if l.strip()]
    hdr = lines[0].split()
    assert hdr[0] == "aag", f"Bad header: {hdr}"
    M, I, L, O, A = map(int, hdr[1:6])
    assert M == I + L + A, f"Non-compact AIGER: {hdr}"
    idx = 1 + I
    latches = [lines[idx + i].split()[1:] for i in range(L)]
    idx += L
    outputs = lines[idx : idx + O]
    idx += O
    ands = [tuple(map(int, lines[idx + i].split())) for i in range(A)]

    def enc(x: int) -> bytes:
        out = bytearray()
        while x >= 0x80:
            out.append((x & 0x7F) | 0x80)
            x >>= 7
        out.append(x)
        return bytes(out)

    buf = bytearray(f"aig {M} {I} {L} {O} {A}\n".encode("ascii"))
    for lat in latches:
        buf.extend((" ".join(lat) + "\n").encode("ascii"))
    for o in outputs:
        buf.extend((o + "\n").encode("ascii"))
    for lhs, r0, r1 in ands:
        if r0 < r1:
            r0, r1 = r1, r0
        assert lhs > r0 >= r1 >= 0, f"Invalid AND order: {lhs} {r0} {r1}"
        buf.extend(enc(lhs - r0))
        buf.extend(enc(r0 - r1))
    aig_path.write_bytes(bytes(buf))
    return {"M": M, "I": I, "L": L, "O": O, "A": A}


def parse_ps(clean: str) -> list[tuple[int, int]]:
    return [(int(a), int(l)) for a, l in re.findall(r"\band\s*=\s*(\d+)\s+lev\s*=\s*(\d+)", clean)]


def run_abc(abc_bin: Path, cmd: str, timeout: int) -> tuple[int, str, float]:
    t0 = time.monotonic()
    try:
        p = subprocess.run([str(abc_bin), "-c", cmd], capture_output=True, text=True, timeout=max(10, int(timeout)))
        dt = time.monotonic() - t0
        clean = re.sub(r"\x1b\[[0-9;]*m", "", p.stdout + "\n" + p.stderr)
        return p.returncode, clean, dt
    except subprocess.TimeoutExpired:
        return -1, "TIMEOUT", time.monotonic() - t0


def clamp_timeout(deadline: float, nominal_s: int, reserve_s: int = 10) -> int:
    rem = int(deadline - time.monotonic()) - reserve_s
    return max(10, min(nominal_s, rem))


def restore_seq_latches(orig_seq_aag: Path, comb_aig: Path, out_seq_aag: Path, out_seq_aig: Path) -> dict[str, int]:
    comb_aag = comb_aig.with_suffix(".comb.aag")
    aig_to_aag(comb_aig, comb_aag)
    orig_lines = [l for l in orig_seq_aag.read_text(encoding="ascii").splitlines() if l.strip()]
    hdr_o = orig_lines[0].split()
    Io, Lo, Oo, Ao = int(hdr_o[2]), int(hdr_o[3]), int(hdr_o[4]), int(hdr_o[5])
    orig_latches = [orig_lines[1 + Io + i].split() for i in range(Lo)]
    trailing = orig_lines[1 + Io + Lo + Oo + Ao :]

    c_lines = [l for l in comb_aag.read_text(encoding="ascii").splitlines() if l.strip()]
    hdr_c = c_lines[0].split()
    Ic, Lc, Oc, Ac = int(hdr_c[2]), int(hdr_c[3]), int(hdr_c[4]), int(hdr_c[5])
    assert Lc == 0 and Ic == Io + Lo and Oc == Oo + Lo, f"Boundary mismatch: {hdr_c} vs {hdr_o}"
    c_pos = c_lines[1 + Ic : 1 + Ic + Oc]
    c_ands = c_lines[1 + Ic + Oc : 1 + Ic + Oc + Ac]

    out = [f"aag {Io + Lo + Ac} {Io} {Lo} {Oo} {Ac}"]
    for i in range(Io):
        out.append(str(2 * (i + 1)))
    for l in range(Lo):
        q = 2 * (Io + l + 1)
        d = c_pos[Oo + l]
        init = orig_latches[l][2] if len(orig_latches[l]) > 2 else ""
        if init and init not in ("0", "1") and init == orig_latches[l][0]:
            init = str(q)
        out.append(f"{q} {d} {init}".strip())
    for o in range(Oo):
        out.append(c_pos[o])
    out.extend(c_ands)
    out.extend(trailing)
    out_seq_aag.write_text("\n".join(out) + "\n", encoding="ascii")
    comb_aag.unlink(missing_ok=True)
    return aag_to_aig(out_seq_aag, out_seq_aig)


# =============================================================================
# 9A + 9C: Immutable Diversity-Aware Snapshot Archive with Structural Fingerprints
# =============================================================================
@dataclasses.dataclass
class SnapshotEntry:
    sha: str
    family: str
    tag: str
    aig_path: Path
    aag_path: Path
    and_count: int
    lev: int
    is_escape: bool
    gen_added: int


class DiversityArchive:
    """9A + 9C: Immutable content-addressed snapshot store + stratified diversity selection."""

    def __init__(self, snap_dir: Path, win_bin: Path):
        self.snap_dir = snap_dir
        self.snap_dir.mkdir(parents=True, exist_ok=True)
        self.win_bin = win_bin
        self.entries: dict[str, SnapshotEntry] = {}  # sha -> SnapshotEntry
        self.dist_cache: dict[tuple[str, str], float] = {}

    def add(self, family: str, tag: str, src_aig: Path, src_aag: Path | None,
            and_count: int, lev: int, gen: int, is_escape: bool = False) -> SnapshotEntry:
        sha = file_sha256(src_aig)
        if sha in self.entries:
            ent = self.entries[sha]
            ent.gen_added = max(ent.gen_added, gen)
            if lev >= 0 and (ent.lev < 0 or lev < ent.lev):
                ent.lev = lev
            return ent
        imm_aig = self.snap_dir / f"{sha[:16]}.aig"
        imm_aag = self.snap_dir / f"{sha[:16]}.aag"
        if not imm_aig.is_file():
            shutil.copy2(src_aig, imm_aig)
        if not imm_aag.is_file():
            if src_aag is not None and src_aag.is_file():
                shutil.copy2(src_aag, imm_aag)
            else:
                aig_to_aag(imm_aig, imm_aag)
        ent = SnapshotEntry(
            sha=sha, family=family, tag=tag, aig_path=imm_aig, aag_path=imm_aag,
            and_count=and_count, lev=lev, is_escape=is_escape, gen_added=gen,
        )
        self.entries[sha] = ent
        return ent

    def _compute_distances(self, subset: list[SnapshotEntry]) -> dict[tuple[str, str], float]:
        if len(subset) < 2:
            return {}
        # Check if all pairs are cached
        missing = False
        for i in range(len(subset)):
            for j in range(i + 1, len(subset)):
                key = (min(subset[i].sha, subset[j].sha), max(subset[i].sha, subset[j].sha))
                if key not in self.dist_cache:
                    missing = True
                    break
            if missing:
                break
        if missing and self.win_bin.is_file():
            cmd = [str(self.win_bin), "fingerprint", "--sketch", "4096"] + [str(e.aag_path) for e in subset]
            try:
                p = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
                if p.returncode == 0:
                    data = json.loads(p.stdout)
                    mat = data["jaccard_distance"]
                    for i in range(len(subset)):
                        for j in range(i + 1, len(subset)):
                            k = (min(subset[i].sha, subset[j].sha), max(subset[i].sha, subset[j].sha))
                            self.dist_cache[k] = float(mat[i][j])
            except Exception:
                pass
        return self.dist_cache

    def distance(self, a: SnapshotEntry, b: SnapshotEntry) -> float:
        if a.sha == b.sha:
            return 0.0
        k = (min(a.sha, b.sha), max(a.sha, b.sha))
        return self.dist_cache.get(k, 0.25 if a.family != b.family else 0.05)

    def prune_stratified(self, best_and: int) -> None:
        """Retain stratified diversity buckets (Area=3, Depth=2, Structural=4, Escape=3, Recent=2 -> max 14)."""
        all_e = [e for e in self.entries.values() if e.aig_path.is_file() and e.and_count <= int(best_and * 1.03)]
        if len(all_e) <= 14:
            return
        self._compute_distances(all_e)
        kept: dict[str, SnapshotEntry] = {}

        # 1. Area Elites (3)
        for e in sorted(all_e, key=lambda x: (x.and_count, x.lev if x.lev >= 0 else 10**9))[:3]:
            kept[e.sha] = e
        # 2. Depth Elites (2)
        depth_cands = [e for e in all_e if e.lev > 0 and e.and_count <= int(best_and * 1.02)]
        for e in sorted(depth_cands, key=lambda x: (x.lev, x.and_count)):
            if len([k for k in kept.values()]) >= 5:
                break
            kept[e.sha] = e
        # 3. Structural Elites (4): greedy farthest-point Jaccard sampling
        for _ in range(4):
            rem = [e for e in all_e if e.sha not in kept and e.and_count <= int(best_and * 1.025)]
            if not rem:
                break
            best_div = max(rem, key=lambda c: min(self.distance(c, k) for k in kept.values()))
            kept[best_div.sha] = best_div
        # 4. Escape Elites (3): non-monotonic escapes up to +2.5%
        esc = [e for e in all_e if e.sha not in kept and e.is_escape]
        esc.sort(key=lambda x: (-x.gen_added, x.and_count))
        for e in esc[:3]:
            kept[e.sha] = e
        # 5. Recent Elites (2)
        rec = [e for e in all_e if e.sha not in kept]
        rec.sort(key=lambda x: (-x.gen_added, x.and_count))
        for e in rec[:2]:
            kept[e.sha] = e

        self.entries = kept

    def select_choice_parents(self, best_sha: str, best_and: int, max_parents: int) -> tuple[list[SnapshotEntry], float]:
        """9C: Score S_i = -alpha*(A_i-A_min)/A_min - beta*(L_i-L_min)/L_min + gamma*min_D_i."""
        pool = [e for e in self.entries.values() if e.aig_path.is_file() and e.and_count <= int(best_and * 1.025)]
        if not pool:
            return [], 0.0
        self._compute_distances(pool)
        a_min = min(e.and_count for e in pool)
        valid_levs = [e.lev for e in pool if e.lev > 0]
        l_min = min(valid_levs) if valid_levs else 1

        chosen: list[SnapshotEntry] = []
        chosen_shas: set[str] = set()
        # Always include current leader first
        if best_sha in self.entries:
            chosen.append(self.entries[best_sha])
            chosen_shas.add(best_sha)
        else:
            leader = min(pool, key=lambda x: x.and_count)
            chosen.append(leader)
            chosen_shas.add(leader.sha)

        # Include shallowest elite if distinct
        if valid_levs and len(chosen) < max_parents:
            shallow = min([e for e in pool if e.lev > 0 and e.sha not in chosen_shas],
                          key=lambda x: (x.lev, x.and_count), default=None)
            if shallow is not None:
                chosen.append(shallow)
                chosen_shas.add(shallow.sha)

        # Greedily add remaining parents maximizing diversity-aware composite score S_i
        alpha, beta, gamma = 1.0, 0.12, 0.08
        while len(chosen) < max_parents:
            rem = [e for e in pool if e.sha not in chosen_shas]
            if not rem:
                break
            best_c = None
            best_s = -1e18
            for c in rem:
                d_min = min(self.distance(c, p) for p in chosen)
                a_pen = (c.and_count - a_min) / max(1.0, float(a_min))
                l_pen = ((c.lev - l_min) / max(1.0, float(l_min))) if c.lev > 0 else 0.0
                # Slightly prioritize escape candidates with strong structural distance
                esc_bonus = 0.005 if (c.is_escape and d_min >= 0.08) else 0.0
                score = -alpha * a_pen - beta * l_pen + gamma * d_min + esc_bonus
                if score > best_s:
                    best_s = score
                    best_c = c
            if best_c is None:
                break
            chosen.append(best_c)
            chosen_shas.add(best_c.sha)

        # Average pairwise Jaccard diversity among chosen parents (for telemetry!)
        dists = [self.distance(chosen[i], chosen[j]) for i in range(len(chosen)) for j in range(i + 1, len(chosen))]
        avg_div = sum(dists) / len(dists) if dists else 0.0
        return chosen, round(avg_div, 4)


# =============================================================================
# 9B: Adaptive SatRAR Budget Scheduler (EMA Q_i + Cooldown + Global-Delta Tracking)
# =============================================================================
class AdaptiveSatRarBudget:
    def __init__(self, full_s: int, fast_s: int):
        self.full_s = full_s
        self.fast_s = fast_s
        self.ema_rate: dict[str, float] = {}          # operator -> AND/s EMA
        self.low_streak: dict[str, int] = {}          # operator -> consecutive low-yield calls
        self.cooldown_until: dict[str, int] = {}      # operator -> gen number until re-enabled

    def decide_budget(self, op: str, gen: int, refreshed_global: bool, empty_gens: int,
                      is_large: bool) -> int:
        """Returns SatRAR time limit in seconds (0 = skip SatRAR for this operator this gen)."""
        # Always run full SatRAR on Gen 1 RRR (historically highest AND/s!)
        if gen == 1 and op == "rrr":
            return self.full_s
        # Always run full/strong SatRAR when Choice or Window just broke Global Best!
        if refreshed_global and op in ("choice", "window", "rrr"):
            return self.full_s if not is_large else max(self.fast_s, int(self.full_s * 0.85))
        # On stall wake-up (empty_gens >= 2), allow fast exploration probe
        if empty_gens >= 2 and op in ("rrr", "choice", "window"):
            return self.fast_s
        # Respect diminishing-returns cooldown
        if gen < self.cooldown_until.get(op, 0):
            return 0
        # For kicks (mockturtle/egraph/odc), skip by default on large circuits unless EMA is strong
        if op.startswith("kick_"):
            q = self.ema_rate.get(op, 1.5 if not is_large else 0.6)
            if is_large and not refreshed_global and q < 1.2:
                return 0
            return self.fast_s if q >= 0.8 else 0
        # For subsequent RRR/Choice without global improvement
        q = self.ema_rate.get(op, 2.0)
        if q >= 2.5:
            return self.full_s
        if q >= 0.8:
            return self.fast_s
        return 0

    def update(self, op: str, local_delta: int, global_delta: int, elapsed_s: float, gen: int) -> None:
        rate = max(0.0, float(local_delta) / max(1.0, elapsed_s))
        # Weight global improvements higher than local-only reductions
        eff_rate = rate + (2.0 * float(global_delta) / max(1.0, elapsed_s))
        prev = self.ema_rate.get(op, eff_rate)
        self.ema_rate[op] = 0.7 * prev + 0.3 * eff_rate
        if eff_rate < 0.8 and global_delta == 0:
            self.low_streak[op] = self.low_streak.get(op, 0) + 1
            if self.low_streak[op] >= 2:
                self.cooldown_until[op] = gen + 2
                self.low_streak[op] = 0
        else:
            self.low_streak[op] = 0


# =============================================================================
# 9H: UCB1 Operator Portfolio Scheduler
# =============================================================================
class UcbPortfolio:
    def __init__(self, arms: list[str], c_explore: float = 1.2):
        self.arms = arms
        self.c = c_explore
        self.counts: dict[str, int] = {a: 0 for a in arms}
        self.rewards: dict[str, float] = {a: 0.0 for a in arms}
        self.total_pulls = 0

    def select(self) -> str:
        for a in self.arms:
            if self.counts[a] == 0:
                return a
        best_a = self.arms[0]
        best_score = -1e18
        for a in self.arms:
            mean_r = self.rewards[a] / self.counts[a]
            ucb = mean_r + self.c * math.sqrt(math.log(max(2, self.total_pulls)) / self.counts[a])
            if ucb > best_score:
                best_score = ucb
                best_a = a
        return best_a

    def update(self, arm: str, global_saved: int, wall_s: float) -> None:
        if arm not in self.counts:
            return
        # Reward = net global ANDs saved per minute (log-damped so one early spike doesn't freeze exploration)
        per_min = max(0.0, float(global_saved) / max(0.2, wall_s / 60.0))
        reward = math.log1p(per_min)
        self.counts[arm] += 1
        self.rewards[arm] += reward
        self.total_pulls += 1


# =============================================================================
# Core Operators: SatRAR, RRR, Escape Kicks, Window LNS (9E+9F), Diverse SAT Parents (9G)
# =============================================================================
def run_satrar(
    satrar_bin: Path, abc_bin: Path, in_aag: Path, out_aag: Path, seed: int, limit_s: int,
    satrar_mode: str = "stall_lookahead", pair_probes: int = 16, stall_rounds: int = 8,
    dump_hotspots: Path | None = None, threads: int = 8,
) -> dict:
    env = os.environ.copy()
    env["SATRAR_ABC_EXE"] = str(abc_bin)
    out_aag.unlink(missing_ok=True)
    cmd = [
        str(satrar_bin), "rar_optimize",
        "--input", str(in_aag),
        "--output", str(out_aag),
        "--threads", str(threads),
        "--batch1", "64",
        "--seed", str(seed),
        "--rank-alternatives",
        "--adaptive-batch",
        "--max-pair-probes", str(pair_probes),
        "--max-batch-commit", "8",
        "--cec-shortlist", "4",
        "--checkpoint-every", "50",
        "--checkpoint-interval-seconds", "35",
        "--checkpoint-only-cec",
        "--multi-pass",
        "--compact-logs",
        "--limit-seconds", str(max(8, limit_s)),
    ]
    if satrar_mode == "stall_lookahead":
        cmd.extend([
            "--policy", "lookahead2",
            "--greedy-on-positive",
            "--causal-zero-lookahead",
            "--lookahead-stall-rounds", str(stall_rounds),
            "--width", "1",
            "--batch2", "12",
            "--tiered-pair-probes",
        ])
    elif satrar_mode == "tiered_pair":
        cmd.extend(["--policy", "greedy", "--tiered-pair-probes"])
    else:
        cmd.extend(["--policy", "greedy"])
    if dump_hotspots is not None:
        cmd.extend(["--dump-hotspots", str(dump_hotspots)])

    t0 = time.monotonic()
    p = subprocess.run(cmd, env=env, capture_output=True, text=True)
    dt = time.monotonic() - t0
    log = p.stdout + "\n" + p.stderr
    hist_line = ""
    for line in log.splitlines():
        s = line.strip()
        if s.startswith("gain_histogram "):
            hist_line = s
    return {"srar_s": round(dt, 2), "hist_line": hist_line, "log": log}


def run_rrr_transduction(
    abc_bin: Path, base_aig: Path, base_aag: Path, rdir: Path, variant: str,
    seed: int, cap_s: int, K: int, L: int, max_wall_s: int,
) -> dict:
    rdir.mkdir(parents=True, exist_ok=True)
    out_comb = rdir / "01_rrr_comb.aig"
    out_seq_aag = rdir / "01_rrr.aag"
    out_seq_aig = rdir / "01_rrr.aig"
    # CRITICAL: `-R {seed}` is the random seed; `-S` is SAT verbosity (keep default 0!).
    if variant == "deepsyn_Y2":
        rcmd = f"&read {base_aig}; &ps; &rrr -X 2 -Y 2 -Z 1 -K {K} -L {L} -B 4 -J 8 -R {seed} -e -T {cap_s}; &ps; &write {out_comb}; quit"
    elif variant == "multi_X1":
        rcmd = f"&read {base_aig}; &ps; &rrr -X 1 -Y 1 -Z 1 -K {K} -L {L} -B 4 -J 8 -R {seed} -e -T {cap_s}; &ps; &write {out_comb}; quit"
    elif variant == "transtoch_Y1":
        rcmd = f"&read {base_aig}; &ps; &rrr -X 2 -Y 1 -Z 0 -K {K} -L {L} -B 4 -J 8 -R {seed} -e -T {cap_s}; &ps; &write {out_comb}; quit"
    else:
        rcmd = f"&read {base_aig}; &ps; &rrr2 -T {cap_s} -X 5 -Y 2; &ps; &write {out_comb}; quit"

    _, rout, dt = run_abc(abc_bin, rcmd, timeout=max_wall_s)
    (rdir / "01_rrr.log").write_text(rout, encoding="utf-8")
    if not out_comb.is_file() or "TIMEOUT" in rout:
        return {"ok": False, "rrr_s": round(dt, 2)}
    try:
        restore_seq_latches(base_aag, out_comb, out_seq_aag, out_seq_aig)
    except Exception:
        return {"ok": False, "rrr_s": round(dt, 2)}
    _, cout, cdt = run_abc(abc_bin, f"&cec {base_aig} {out_seq_aig}; &read {out_seq_aig}; &ps; quit", timeout=min(120, max_wall_s))
    ps = parse_ps(cout)
    ok = ("Networks are equivalent." in cout) and bool(ps)
    return {
        "ok": ok, "and": ps[-1][0] if ps else 10**9, "lev": ps[-1][1] if ps else -1,
        "aig": out_seq_aig, "aag": out_seq_aag, "rrr_s": round(dt + cdt, 2),
    }


def run_escape_kick(
    abc_bin: Path, mt_bin: Path | None, eg_bin: Path | None,
    base_aig: Path, base_aag: Path, arm: dict, kdir: Path, timeout_s: int,
) -> dict:
    kdir.mkdir(parents=True, exist_ok=True)
    kname = arm["name"]
    kick_aig = kdir / "01_kick.aig"
    kick_aag = kdir / "01_kick.aag"
    if arm["kind"] in ("mt", "egraph"):
        exe = mt_bin if arm["kind"] == "mt" else eg_bin
        if exe is None or not exe.is_file():
            return {"name": kname, "ok": False, "kick_s": 0.0}
        t0 = time.monotonic()
        try:
            p = subprocess.run([str(exe), "--mode", arm["mode"], "--input", str(base_aag), "--output", str(kick_aag)],
                               capture_output=True, text=True, timeout=max(10, timeout_s))
            kdt = time.monotonic() - t0
            if p.returncode != 0 or not kick_aag.is_file():
                return {"name": kname, "ok": False, "kick_s": round(kdt, 2)}
            aag_to_aig(kick_aag, kick_aig)
        except subprocess.TimeoutExpired:
            return {"name": kname, "ok": False, "kick_s": round(time.monotonic() - t0, 2)}
    else:
        _, kout, kdt = run_abc(abc_bin, f"&read {base_aig}; &ps; {arm['cmd']}; &ps; &write {kick_aig}; quit", timeout=timeout_s)
        if not kick_aig.is_file() or "TIMEOUT" in kout:
            return {"name": kname, "ok": False, "kick_s": round(kdt, 2)}

    col_aig = kdir / "01_col.aig"
    col_aag = kdir / "01_col.aag"
    _, cout, cdt = run_abc(
        abc_bin,
        f"&read {kick_aig}; &ps; {FAST_COLLAPSE}; &ps; &write {col_aig}; &cec {base_aig} {col_aig}; quit",
        timeout=max(20, timeout_s),
    )
    if "Networks are equivalent." not in cout or not col_aig.is_file():
        return {"name": kname, "ok": False, "kick_s": round(kdt + cdt, 2)}
    ps = parse_ps(cout)
    if not ps:
        return {"name": kname, "ok": False, "kick_s": round(kdt + cdt, 2)}
    aig_to_aag(col_aig, col_aag)
    return {
        "name": kname, "ok": True, "is_escape": arm.get("is_escape", False), "tol": arm.get("tol", 1.015),
        "kick_and": ps[0][0], "col_and": ps[-1][0], "col_lev": ps[-1][1],
        "col_aig": col_aig, "col_aag": col_aag, "kick_s": round(kdt, 2), "col_s": round(cdt, 2),
    }


def optimize_single_window(
    abc_bin: Path, satrar_bin: Path, w_rec: dict, wdir: Path, seed: int, deadline: float,
    reserve_s: int, use_satrar: bool = True,
) -> dict:
    """Optimize one pure-combinational convex window locally (ODC + RRR + Choice + Gate-Native SatRAR) + Local &cec."""
    orig_w_aag = Path(w_rec["aag"])
    orig_w_aig = wdir / f"win_{w_rec['index']:02d}_orig.aig"
    orig_hdr = aag_to_aig(orig_w_aag, orig_w_aig)
    orig_and = orig_hdr["A"]
    if orig_and < 32 or (deadline - time.monotonic()) <= reserve_s + 20:
        return {"index": w_rec["index"], "improved": False, "orig_and": orig_and, "opt_and": orig_and}

    # 1. Independent local branches starting cleanly from orig_w_aig (NOT cascading over expanded ODC!)
    odc_aig = wdir / f"win_{w_rec['index']:02d}_odc.aig"
    rrr_aig = wdir / f"win_{w_rec['index']:02d}_rrr.aig"

    to_local = clamp_timeout(deadline, 35, reserve_s)
    # Branch A: Silent multi-add &rrr (-R seed, -X 2 -Y 2 -e) directly on orig_w_aig!
    cmd_rrr = (
        f"&read {orig_w_aig}; &rrr -X 2 -Y 2 -Z 1 -K 2500 -L 400 -B 2 -J 4 -R {seed} -e -T 10; "
        f"&fraig; &dc2; &resub -K 16 -N 3 -l; &dc2; &write {rrr_aig}; quit"
    )
    run_abc(abc_bin, cmd_rrr, timeout=to_local)

    # Branch B: Independent 6-LUT ODC + dch/dc2 decomposition branch on orig_w_aig!
    cmd_odc = (
        f"&read {orig_w_aig}; &put; if -K 6 -g; strash; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; "
        f"strash; dc2; dch; dc2; &get; &fraig; &dc2; &resub -K 16 -N 3 -l; &dc2; &write {odc_aig}; quit"
    )
    run_abc(abc_bin, cmd_odc, timeout=to_local)

    # Check direct winners + Fuse orig + rrr + odc via local multi-view Choice (F2, F3, MFS2)
    cands = [p for p in [orig_w_aig, rrr_aig, odc_aig] if p.is_file()]
    best_w_aig = orig_w_aig
    best_w_and = orig_and
    for p_cand in [rrr_aig, odc_aig]:
        if p_cand.is_file():
            _, rout, _ = run_abc(abc_bin, f"&cec {orig_w_aig} {p_cand}; &read {p_cand}; &ps; quit", timeout=15)
            rps = parse_ps(rout)
            if "Networks are equivalent." in rout and rps and rps[-1][0] < best_w_and:
                best_w_and = rps[-1][0]
                best_w_aig = p_cand

    if len(cands) >= 2 and (deadline - time.monotonic()) > reserve_s + 15:
        store = "; ".join(f"read_aiger {p}; fraig_store" for p in cands)
        for vtag, vmap in [("F2", "if -K 4 -a -F 2"), ("F3", "if -K 4 -a -F 3"), ("MFS2", "if -K 4 -a -F 2; mfs2 -W 6 -M 1000 -e -d")]:
            vaig = wdir / f"win_{w_rec['index']:02d}_{vtag}.aig"
            _, vout, _ = run_abc(
                abc_bin,
                f"{store}; fraig_restore; {vmap}; strash; dc2; dch; dc2; &get; &fraig; &dc2; &resub -K 16 -N 3 -l; &dc2; &ps; &write {vaig}; &cec {orig_w_aig} {vaig}; quit",
                timeout=clamp_timeout(deadline, 25, reserve_s),
            )
            vps = parse_ps(vout)
            if "Networks are equivalent." in vout and vaig.is_file() and vps and vps[-1][0] < best_w_and:
                best_w_and = vps[-1][0]
                best_w_aig = vaig

    # 2. Fast Gate-Native SatRAR pass on the ~10k window (runs at 15,000+ q/s!)
    opt_w_aag = wdir / f"win_{w_rec['index']:02d}_opt.aag"
    aig_to_aag(best_w_aig, opt_w_aag)
    if use_satrar and (deadline - time.monotonic()) > reserve_s + 20:
        srar_w_aag = wdir / f"win_{w_rec['index']:02d}_srar.aag"
        srar_w_aig = wdir / f"win_{w_rec['index']:02d}_srar.aig"
        run_satrar(
            satrar_bin, abc_bin, opt_w_aag, srar_w_aag, seed=seed + 19, limit_s=8,
            satrar_mode="tiered_pair", pair_probes=16, threads=4,
        )
        if srar_w_aag.is_file():
            shdr = aag_to_aig(srar_w_aag, srar_w_aig)
            # Final polish + strict Local &cec
            pol_w_aig = wdir / f"win_{w_rec['index']:02d}_pol.aig"
            _, pout, _ = run_abc(
                abc_bin,
                f"&read {srar_w_aig}; &fraig; &dc2; &resub -K 12 -N 2 -l; &dc2; &ps; &write {pol_w_aig}; &cec {orig_w_aig} {pol_w_aig}; quit",
                timeout=20,
            )
            pps = parse_ps(pout)
            if "Networks are equivalent." in pout and pol_w_aig.is_file() and pps and pps[-1][0] < best_w_and:
                best_w_and = pps[-1][0]
                best_w_aig = pol_w_aig
                aig_to_aag(pol_w_aig, opt_w_aag)
            elif shdr["A"] < best_w_and:
                _, cout, _ = run_abc(abc_bin, f"&cec {orig_w_aig} {srar_w_aig}; quit", timeout=15)
                if "Networks are equivalent." in cout:
                    best_w_and = shdr["A"]
                    shutil.copy2(srar_w_aag, opt_w_aag)

    return {
        "index": w_rec["index"],
        "manifest": Path(w_rec["manifest"]),
        "opt_aag": opt_w_aag,
        "improved": best_w_and < orig_and,
        "orig_and": orig_and,
        "opt_and": best_w_and,
        "local_saved": orig_and - best_w_and,
        "sat_score": w_rec.get("sat_score", 0.0),
    }


def run_window_lns(
    win_bin: Path, abc_bin: Path, satrar_bin: Path, base_aig: Path, base_aag: Path,
    wdir: Path, mode: str, win_size: int, shift: float, hotspots_path: Path | None,
    max_windows: int, seed: int, deadline: float, reserve_s: int,
) -> dict:
    """9E + 9F: Sequential-Safe Window LNS (extract -> parallel optimize + local CEC -> stitch + global CEC -> cleanup)."""
    t0 = time.monotonic()
    wdir.mkdir(parents=True, exist_ok=True)
    ext_cmd = [
        str(win_bin), "extract",
        "--input", str(base_aag),
        "--out-dir", str(wdir),
        "--mode", mode,
        "--window-size", str(win_size),
        "--max-windows", str(max_windows),
        "--shift", f"{shift:.2f}",
    ]
    if mode == "sat-guided" and hotspots_path is not None and hotspots_path.is_file():
        ext_cmd.extend(["--scores", str(hotspots_path)])
    p = subprocess.run(ext_cmd, capture_output=True, text=True, timeout=30)
    if p.returncode != 0:
        return {"ok": False, "mode": mode, "wall_s": round(time.monotonic() - t0, 2), "err": p.stderr}
    ext_data = json.loads(p.stdout)
    wins = ext_data.get("windows", [])
    if not wins:
        return {"ok": False, "mode": mode, "wall_s": round(time.monotonic() - t0, 2)}

    # Optimize top windows in parallel (2 workers so 4-thread SatRAR & 4-thread &rrr don't oversubscribe 8-core CPU!)
    win_results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:
        futs = [
            ex.submit(optimize_single_window, abc_bin, satrar_bin, w, wdir, seed + w["index"] * 17, deadline, reserve_s, True)
            for w in wins
        ]
        for fut in futs:
            win_results.append(fut.result())

    # Sort improving windows by largest local_saved first; stitch sequentially ONLY when disjoint or re-verified!
    # Note: because windows in topo mode are strictly disjoint, we stitch sequentially and re-verify!
    # In sat-guided mode (<=35% overlap), if two windows overlap we stitch the top non-overlapping winners safely
    # or stitch one by one checking global &cec (since manifest vars from base_aag only apply directly to base_aag,
    # for overlapping sets we apply the best single window first, or stitch all strictly disjoint ones in one pass!).
    improving = sorted([r for r in win_results if r["improved"]], key=lambda x: -x["local_saved"])
    if not improving:
        return {"ok": False, "mode": mode, "windows": len(wins), "improved_wins": 0, "wall_s": round(time.monotonic() - t0, 2)}

    # Check disjointness of window_vars when stitching multiple windows onto base_aag;
    # actually `stitch` mutates variable IDs on compactAag(), so stitching multiple windows requires
    # EITHER stitching only the best window OR re-extracting. Even better: stitch each top-3 improving window
    # independently against base_aag (takes 0.05s!) -> keep ALL distinct stitched outputs as Choice parents
    # AND take the best stitched output forward into Global Cleanup!
    stitched_candidates = []
    best_st_aig, best_st_aag, best_st_and, best_st_lev = None, None, 10**9, -1
    for rank, wr in enumerate(improving[:4]):
        if (deadline - time.monotonic()) <= reserve_s + 15:
            break
        st_aag = wdir / f"stitched_r{rank}_w{wr['index']:02d}.aag"
        st_aig = wdir / f"stitched_r{rank}_w{wr['index']:02d}.aig"
        sp = subprocess.run(
            [str(win_bin), "stitch", "--global", str(base_aag), "--manifest", str(wr["manifest"]),
             "--opt-win", str(wr["opt_aag"]), "--output", str(st_aag)],
            capture_output=True, text=True, timeout=30,
        )
        if sp.returncode != 0 or not st_aag.is_file():
            continue
        aag_to_aig(st_aag, st_aig)
        _, cout, _ = run_abc(
            abc_bin,
            f"&cec {base_aig} {st_aig}; &read {st_aig}; &ps; quit",
            timeout=clamp_timeout(deadline, 120, reserve_s),
        )
        cps = parse_ps(cout)
        if "Networks are equivalent." in cout and cps:
            sand, slev = cps[-1]
            stitched_candidates.append((st_aig, st_aag, sand, slev, wr["index"]))
            if sand < best_st_and:
                best_st_and, best_st_lev, best_st_aig, best_st_aag = sand, slev, st_aig, st_aag

    if best_st_aig is None:
        return {"ok": False, "mode": mode, "windows": len(wins), "improved_wins": len(improving), "wall_s": round(time.monotonic() - t0, 2)}

    # If multiple windows improved, immediately fuse ALL stitched variants via fast Choice to combine EVERY window's savings!
    fused_aig = wdir / "win_fused.aig"
    fused_aag = wdir / "win_fused.aag"
    if len(stitched_candidates) >= 2 and (deadline - time.monotonic()) > reserve_s + 20:
        store = "; ".join(f"read_aiger {p}; fraig_store" for p, *_ in stitched_candidates)
        _, fout, _ = run_abc(
            abc_bin,
            f"{store}; fraig_restore; if -K 4 -a -F 2; strash; fraig; dc2; &get; {LIGHT_CLEANUP}; &ps; &write {fused_aig}; &cec {base_aig} {fused_aig}; quit",
            timeout=clamp_timeout(deadline, 150, reserve_s),
        )
        fps = parse_ps(fout)
        if "Networks are equivalent." in fout and fused_aig.is_file() and fps and fps[-1][0] < best_st_and:
            best_st_and, best_st_lev = fps[-1]
            aig_to_aag(fused_aig, fused_aag)
            best_st_aig, best_st_aag = fused_aig, fused_aag
    else:
        # Global Cleanup on best stitched window
        cl_aig = wdir / "win_cleanup.aig"
        cl_aag = wdir / "win_cleanup.aag"
        _, clout, _ = run_abc(
            abc_bin,
            f"&read {best_st_aig}; {LIGHT_CLEANUP}; &ps; &write {cl_aig}; &cec {base_aig} {cl_aig}; quit",
            timeout=clamp_timeout(deadline, 150, reserve_s),
        )
        clps = parse_ps(clout)
        if "Networks are equivalent." in clout and cl_aig.is_file() and clps and clps[-1][0] <= best_st_and:
            best_st_and, best_st_lev = clps[-1]
            aig_to_aag(cl_aig, cl_aag)
            best_st_aig, best_st_aag = cl_aig, cl_aag

    return {
        "ok": True, "mode": mode, "windows": len(wins), "improved_wins": len(improving),
        "stitched_count": len(stitched_candidates),
        "best_aig": best_st_aig, "best_aag": best_st_aag, "best_and": best_st_and, "best_lev": best_st_lev,
        "all_stitched": stitched_candidates,
        "wall_s": round(time.monotonic() - t0, 2),
    }


def run_sat_diverse_parents(
    satrar_bin: Path, abc_bin: Path, base_aig: Path, base_aag: Path, sdir: Path,
    seed: int, limit_s: int, deadline: float, reserve_s: int,
) -> list[dict]:
    """9G: Launch 2 diverse parallel Gate-Native SatRAR trajectories -> feed BOTH certified circuits to Choice."""
    sdir.mkdir(parents=True, exist_ok=True)
    configs = [
        ("sat_la2",   "stall_lookahead", seed + 101, 16),
        ("sat_tpair", "tiered_pair",     seed + 211, 24),
    ]
    def _worker(tag, smode, sd, pp):
        oaag = sdir / f"{tag}.aag"
        oaig = sdir / f"{tag}.aig"
        hs = sdir / f"{tag}.hotspots.tsv"
        res = run_satrar(satrar_bin, abc_bin, base_aag, oaag, seed=sd, limit_s=limit_s,
                         satrar_mode=smode, pair_probes=pp, stall_rounds=6, dump_hotspots=hs, threads=4)
        if not oaag.is_file():
            return {"ok": False, "tag": tag}
        hdr = aag_to_aig(oaag, oaig)
        _, cout, _ = run_abc(abc_bin, f"&cec {base_aig} {oaig}; &read {oaig}; &ps; quit",
                             timeout=clamp_timeout(deadline, 90, reserve_s))
        ps = parse_ps(cout)
        ok = ("Networks are equivalent." in cout) and bool(ps)
        return {
            "ok": ok, "tag": tag, "aig": oaig, "aag": oaag, "hotspots": hs,
            "and": ps[-1][0] if ps else hdr["A"], "lev": ps[-1][1] if ps else -1,
            "srar_s": res["srar_s"],
        }

    out = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:
        futs = [ex.submit(_worker, *cfg) for cfg in configs]
        for fut in futs:
            r = fut.result()
            if r.get("ok"):
                out.append(r)
    return out


# =============================================================================
# Main Stage 9 Circuit Runner
# =============================================================================
def resolve_tool(cli_val: str | None, env_key: str, fallbacks: list[Path]) -> Path | None:
    if cli_val:
        p = Path(cli_val).expanduser().resolve()
        return p if p.is_file() else None
    ev = os.environ.get(env_key)
    if ev:
        p = Path(ev).expanduser().resolve()
        if p.is_file():
            return p
    for fb in fallbacks:
        if fb.is_file():
            return fb.resolve()
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description="Stage 9: Adaptive, Diversity-Aware & SAT-Guided Window LNS SatRAR")
    ap.add_argument("--circuits", nargs="+", default=["b17", "b18", "b19"])
    ap.add_argument("--start-mode", choices=["abc_extreme", "continuation"], default="abc_extreme")
    ap.add_argument("--ablation-mode", choices=["full", "topo_window_only", "sat_window_only", "no_window", "adaptive_only"], default="full")
    ap.add_argument("--budget-override", type=int, default=0)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--out-dir", type=str, default="")
    ap.add_argument("--abc-bin", type=str, default=None)
    ap.add_argument("--satrar-bin", type=str, default=None)
    ap.add_argument("--window-bin", type=str, default=None)
    ap.add_argument("--mt-bin", type=str, default=None)
    ap.add_argument("--eg-bin", type=str, default=None)
    args = ap.parse_args()

    scratch_base = Path.home() / ".gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch"
    abc_bin = resolve_tool(args.abc_bin, "SATRAR_ABC_EXE", [scratch_base / "berkeley-abc/abc", Path("/opt/homebrew/bin/yosys-abc")])
    satrar_bin = resolve_tool(args.satrar_bin, "SATRAR_V2_EXE", [ROOT / "satrar-circuit-v2/build-macos/satrar_v2"])
    win_bin = resolve_tool(args.window_bin, "SATRAR_AIG_WINDOW_EXE", [ROOT / "satrar-circuit-v2/build-macos/aig_window"])
    mt_bin = resolve_tool(args.mt_bin, "SATRAR_MOCKTURTLE_KICK", [scratch_base / "mockturtle_kick"])
    eg_bin = resolve_tool(args.eg_bin, "SATRAR_EGRAPH_KICK", [scratch_base / "egraph_kick"])

    if abc_bin is None or satrar_bin is None or win_bin is None:
        print(f"ERROR: missing required tools: abc={abc_bin}, satrar={satrar_bin}, aig_window={win_bin}", file=sys.stderr)
        return 2

    out_root = (
        Path(args.out_dir).expanduser().resolve()
        if args.out_dir
        else ROOT / f"satrar-circuit-v2/results/stage9_{args.start_mode}_{args.ablation_mode}_20261216"
    )
    out_root.mkdir(parents=True, exist_ok=True)
    cases = [c for c in DEFAULT_CASES if c["name"] in args.circuits]
    if args.budget_override > 0:
        for c in cases:
            c = dict(c)
        cases = [dict(c, budget_s=args.budget_override, final_reserve_s=min(c["final_reserve_s"], max(20, args.budget_override // 8))) for c in cases]

    all_summaries = []
    any_cec_failed = False

    for c in cases:
        name = c["name"]
        cdir = out_root / name
        cdir.mkdir(parents=True, exist_ok=True)
        t_start = time.monotonic()
        deadline = t_start + c["budget_s"]
        phase_s = {"init_s": 0.0, "rrr_s": 0.0, "kicks_s": 0.0, "srar_s": 0.0, "choice_s": 0.0, "window_s": 0.0, "polish_s": 0.0}
        op_gains = {"rrr": 0, "odc_kicks": 0, "satrar": 0, "choice": 0, "win_topo": 0, "win_sat": 0, "sat_parents": 0}

        # Build golden original AIG from original .bench
        orig_aig = cdir / f"{name}_orig.aig"
        _, oout, _ = run_abc(abc_bin, f"read_bench {c['orig_bench']}; strash; &get; &ps; &write {orig_aig}; quit", timeout=180)
        ops_ps = parse_ps(oout)
        orig_and, orig_lev = ops_ps[-1]

        # Initialize start circuit
        best_aig = cdir / f"{name}_stage9_best.aig"
        best_aag = cdir / f"{name}_stage9_best.aag"
        dg_aig = cdir / f"{name}_stage9_depth_guarded.aig"
        dg_aag = cdir / f"{name}_stage9_depth_guarded.aag"

        start_src = c["cont_aag"] if args.start_mode == "continuation" else c["abc_extreme_aag"]
        shutil.copy2(start_src, best_aag)
        aag_to_aig(best_aag, best_aig)
        _, iout, _ = run_abc(abc_bin, f"&read {best_aig}; &ps; quit", timeout=60)
        ips = parse_ps(iout)
        best_and, best_lev = ips[-1]
        start_and, start_lev = best_and, best_lev
        depth_guard_cap = best_lev
        dg_and, dg_lev = best_and, best_lev
        shutil.copy2(best_aag, dg_aag)
        shutil.copy2(best_aig, dg_aig)
        phase_s["init_s"] = round(time.monotonic() - t_start, 2)

        # 9A + 9C: Immutable Diversity Archive
        archive = DiversityArchive(cdir / "archive_snapshots", win_bin)
        best_ent = archive.add("init", f"init_{best_and}", best_aig, best_aag, best_and, best_lev, gen=0, is_escape=False)
        best_sha = best_ent.sha

        # 9B: Adaptive SatRAR Budget Scheduler
        is_large = best_and >= 40000
        srar_sched = AdaptiveSatRarBudget(c["srar_full_s"], c["srar_fast_s"])
        latest_hotspots = cdir / "latest_hotspots.tsv"

        # 9H: UCB1 Operator Portfolio
        if args.ablation_mode == "no_window":
            ucb_arms = ["rrr", "odc_kicks", "sat_parents"]
        elif args.ablation_mode == "topo_window_only":
            ucb_arms = ["win_topo", "rrr", "odc_kicks"]
        elif args.ablation_mode == "sat_window_only":
            ucb_arms = ["win_sat", "rrr", "odc_kicks"]
        elif args.ablation_mode == "adaptive_only":
            ucb_arms = ["rrr", "odc_kicks"]
        else:
            ucb_arms = ["rrr", "odc_kicks", "win_topo", "win_sat", "sat_parents"]
        ucb = UcbPortfolio(ucb_arms, c_explore=1.15)

        def maybe_update_best(cand_aig: Path, cand_aag: Path, cand_and: int, cand_lev: int, source_op: str) -> int:
            nonlocal best_and, best_lev, best_sha, dg_and, dg_lev
            gdelta = 0
            if cand_and < best_and:
                gdelta = best_and - cand_and
                best_and, best_lev = cand_and, cand_lev
                shutil.copy2(cand_aag, best_aag)
                shutil.copy2(cand_aig, best_aig)
                best_sha = file_sha256(best_aig)
                op_gains[source_op] = op_gains.get(source_op, 0) + gdelta
            if cand_lev >= 0 and cand_lev <= depth_guard_cap and (cand_and < dg_and or (cand_and == dg_and and cand_lev < dg_lev)):
                dg_and, dg_lev = cand_and, cand_lev
                shutil.copy2(cand_aag, dg_aag)
                shutil.copy2(cand_aig, dg_aig)
            return gdelta

        print(
            f"\n================ [{name}] Stage 9 ({args.start_mode}/{args.ablation_mode}) START "
            f"budget={c['budget_s']}s orig={orig_and} start={start_and}(lev={start_lev}) seed={args.seed} ================",
            flush=True,
        )

        rrr_variants = ["deepsyn_Y2", "multi_X1", "transtoch_Y1", "rrr2_X5_Y2"]
        gen = 0
        empty_gens = 0
        topo_shift_toggle = 0
        gen_logs = []

        while True:
            rem = deadline - time.monotonic()
            if rem <= c["final_reserve_s"] + 35:
                break
            gen += 1
            gdir = cdir / f"gen{gen:02d}"
            gdir.mkdir(parents=True, exist_ok=True)
            gen_base_aig = gdir / "gen_base.aig"
            gen_base_aag = gdir / "gen_base.aag"
            shutil.copy2(best_aig, gen_base_aig)
            shutil.copy2(best_aag, gen_base_aag)
            gen_start_and = best_and
            gen_events = []

            # Pick primary heavy operator(s) for this generation:
            # Gen 1: warm up RRR + ODC Kicks (and dump hotspots for SAT-guided Window!)
            # Gen >= 2: UCB1 dynamically selects best high-yield operator + always run Choice Fusion!
            if gen == 1:
                gen_ops = ["rrr", "odc_kicks"]
                if args.ablation_mode == "sat_window_only":
                    gen_ops = ["rrr", "win_sat"]
                elif args.ablation_mode == "topo_window_only":
                    gen_ops = ["rrr", "win_topo"]
            else:
                chosen_op = ucb.select()
                # If win_sat chosen before hotspots exist, run a quick 10s hotspot dump first
                if chosen_op == "win_sat" and not latest_hotspots.is_file():
                    hs_aag = gdir / "hs_warmup.aag"
                    run_satrar(satrar_bin, abc_bin, gen_base_aag, hs_aag, seed=args.seed * 100 + gen,
                               limit_s=10, satrar_mode="tiered_pair", dump_hotspots=latest_hotspots)
                gen_ops = [chosen_op]

            for op_name in gen_ops:
                rem = deadline - time.monotonic()
                if rem <= c["final_reserve_s"] + 30:
                    break

                # ---- Operator 1: Partitioned &rrr Transduction + Adaptive SatRAR ----
                if op_name == "rrr":
                    t_op = time.monotonic()
                    rrr_var = rrr_variants[(gen - 1) % len(rrr_variants)]
                    r_cap = int(min(c["rrr_cap_s"], max(20, rem - c["final_reserve_s"] - 45)))
                    rrr_dir = gdir / f"rrr_{rrr_var}"
                    rres = run_rrr_transduction(
                        abc_bin, best_aig, best_aag, rrr_dir, rrr_var,
                        seed=args.seed * 1000 + gen * 37 + 11, cap_s=r_cap, K=c["rrr_K"], L=c["rrr_L"],
                        max_wall_s=clamp_timeout(deadline, r_cap + 45, c["final_reserve_s"]),
                    )
                    phase_s["rrr_s"] += rres["rrr_s"]
                    op_gdelta = 0
                    if rres["ok"]:
                        r_and, r_lev = rres["and"], rres["lev"]
                        archive.add(f"rrr_{rrr_var}", f"g{gen}_rrr", rres["aig"], rres["aag"], r_and, r_lev, gen)
                        gd = maybe_update_best(rres["aig"], rres["aag"], r_and, r_lev, "rrr")
                        op_gdelta += gd

                        # 9B: Adaptive SatRAR budget decision
                        srar_lim = srar_sched.decide_budget("rrr", gen, gd > 0, empty_gens, is_large)
                        if srar_lim > 0 and (deadline - time.monotonic()) > c["final_reserve_s"] + 25:
                            srar_lim = min(srar_lim, int(deadline - time.monotonic() - c["final_reserve_s"] - 15))
                            r_srar_aag = rrr_dir / "02_srar.aag"
                            r_srar_aig = rrr_dir / "02_srar.aig"
                            r_pol_aig = rrr_dir / "03_pol.aig"
                            r_pol_aag = rrr_dir / "03_pol.aag"
                            sres = run_satrar(
                                satrar_bin, abc_bin, rres["aag"], r_srar_aag,
                                seed=args.seed * 1000 + gen * 100 + 3, limit_s=srar_lim,
                                satrar_mode="stall_lookahead", pair_probes=16, stall_rounds=8,
                                dump_hotspots=latest_hotspots,
                            )
                            phase_s["srar_s"] += sres["srar_s"]
                            shdr = aag_to_aig(r_srar_aag if r_srar_aag.is_file() else rres["aag"], r_srar_aig)
                            srar_local = r_and - shdr["A"]
                            _, pout, pol_s = run_abc(
                                abc_bin,
                                f"&read {r_srar_aig}; {LIGHT_CLEANUP}; &ps; &write {r_pol_aig}; &cec {gen_base_aig} {r_pol_aig}; quit",
                                timeout=clamp_timeout(deadline, 150, c["final_reserve_s"]),
                            )
                            phase_s["polish_s"] += pol_s
                            pps = parse_ps(pout)
                            pol_cec = "Networks are equivalent." in pout
                            sgd = 0
                            if pol_cec and r_pol_aig.is_file() and pps:
                                pol_and, pol_lev = pps[-1]
                                aig_to_aag(r_pol_aig, r_pol_aag)
                                archive.add("rrr_srar", f"g{gen}_rrr_srar", r_pol_aig, r_pol_aag, pol_and, pol_lev, gen)
                                sgd = maybe_update_best(r_pol_aig, r_pol_aag, pol_and, pol_lev, "satrar")
                                op_gdelta += sgd
                            srar_sched.update("rrr", srar_local, sgd, sres["srar_s"], gen)
                            print(
                                f"  [{name} g{gen:02d} RRR-{rrr_var:11s}] rrr={r_and}({rres['rrr_s']:4.1f}s) "
                                f"-> srar={shdr['A']}(-{srar_local}, {sres['srar_s']:4.1f}s, Q={srar_sched.ema_rate.get('rrr',0):.2f}) "
                                f"| best={best_and} dg={dg_and}@{dg_lev}",
                                flush=True,
                            )
                        else:
                            print(
                                f"  [{name} g{gen:02d} RRR-{rrr_var:11s}] rrr={r_and}({rres['rrr_s']:4.1f}s) "
                                f"[srar skipped by EMA] | best={best_and} dg={dg_and}@{dg_lev}",
                                flush=True,
                            )
                    ucb.update("rrr", op_gdelta, time.monotonic() - t_op)
                    gen_events.append({"op": f"rrr_{rrr_var}", "gdelta": op_gdelta, "best_and": best_and})

                # ---- Operator 2: 9D ODC 6-LUT + E-Graph + mockturtle Parallel Escape Kicks ----
                elif op_name == "odc_kicks":
                    t_op = time.monotonic()
                    k_base_aig = gdir / "k_base.aig"
                    k_base_aag = gdir / "k_base.aag"
                    shutil.copy2(best_aig, k_base_aig)
                    shutil.copy2(best_aag, k_base_aag)
                    k_to = clamp_timeout(deadline, 70, c["final_reserve_s"] + 15)
                    k_results = []
                    with concurrent.futures.ThreadPoolExecutor(max_workers=len(ESCAPE_KICKS)) as ex:
                        futs = [
                            ex.submit(run_escape_kick, abc_bin, mt_bin, eg_bin, k_base_aig, k_base_aag, arm, gdir / f"k_{arm['name']}", k_to)
                            for arm in ESCAPE_KICKS
                        ]
                        for fut in futs:
                            k_results.append(fut.result())
                    k_wall = time.monotonic() - t_op
                    phase_s["kicks_s"] += k_wall
                    op_gdelta = 0
                    valid_k = sorted([r for r in k_results if r["ok"]], key=lambda x: x["col_and"])
                    for r in valid_k:
                        # 9D Non-Monotonic Escape acceptance (+2.5% strictly into Escape Archive, NEVER into best!)
                        if r["col_and"] <= int(best_and * r["tol"]):
                            archive.add(r["name"], f"g{gen}_{r['name']}", r["col_aig"], r["col_aag"],
                                        r["col_and"], r["col_lev"], gen, is_escape=r["is_escape"])
                        op_gdelta += maybe_update_best(r["col_aig"], r["col_aag"], r["col_and"], r["col_lev"], "odc_kicks")

                    # 9B Adaptive SatRAR probe ONLY on best kick if scheduler approves!
                    if valid_k:
                        top_k = valid_k[0]
                        s_op = f"kick_{top_k['name']}"
                        slim = srar_sched.decide_budget(s_op, gen, op_gdelta > 0, empty_gens, is_large)
                        if slim > 0 and (deadline - time.monotonic()) > c["final_reserve_s"] + 25:
                            ks_aag = gdir / f"k_{top_k['name']}/02_srar.aag"
                            ks_aig = gdir / f"k_{top_k['name']}/02_srar.aig"
                            sres = run_satrar(
                                satrar_bin, abc_bin, top_k["col_aag"], ks_aag,
                                seed=args.seed * 1000 + gen * 83 + 5, limit_s=slim,
                                satrar_mode="tiered_pair", pair_probes=16, dump_hotspots=latest_hotspots,
                            )
                            phase_s["srar_s"] += sres["srar_s"]
                            if ks_aag.is_file():
                                shdr = aag_to_aig(ks_aag, ks_aig)
                                _, cout, _ = run_abc(abc_bin, f"&cec {k_base_aig} {ks_aig}; &read {ks_aig}; &ps; quit", timeout=60)
                                cps = parse_ps(cout)
                                sgd = 0
                                if "Networks are equivalent." in cout and cps:
                                    archive.add(s_op, f"g{gen}_{s_op}", ks_aig, ks_aag, cps[-1][0], cps[-1][1], gen)
                                    sgd = maybe_update_best(ks_aig, ks_aag, cps[-1][0], cps[-1][1], "satrar")
                                    op_gdelta += sgd
                                srar_sched.update(s_op, top_k["col_and"] - shdr["A"], sgd, sres["srar_s"], gen)

                    print(
                        f"  [{name} g{gen:02d} ESCAPE-KICKS({k_wall:.1f}s)] "
                        + ", ".join(f"{r['name']}={r['col_and']}@{r['col_lev']}" if r["ok"] else f"{r['name']}=FAIL" for r in k_results)
                        + f" | best={best_and}",
                        flush=True,
                    )
                    ucb.update("odc_kicks", op_gdelta, time.monotonic() - t_op)
                    gen_events.append({"op": "odc_kicks", "gdelta": op_gdelta, "best_and": best_and})

                # ---- Operator 3 & 4: 9E Shifted Topo Window LNS / 9F SAT-Guided Adaptive Window LNS ----
                elif op_name in ("win_topo", "win_sat"):
                    t_op = time.monotonic()
                    wmode = "topo" if op_name == "win_topo" else "sat-guided"
                    shift_val = 0.0 if (topo_shift_toggle % 2 == 0) else 0.5
                    if op_name == "win_topo":
                        topo_shift_toggle += 1
                    max_w = 2 if name == "b17" else (4 if name == "b18" else 6)
                    wres = run_window_lns(
                        win_bin, abc_bin, satrar_bin, best_aig, best_aag,
                        gdir / f"lns_{op_name}", mode=wmode, win_size=c["win_size"],
                        shift=shift_val, hotspots_path=latest_hotspots, max_windows=max_w,
                        seed=args.seed * 1000 + gen * 53 + 7, deadline=deadline, reserve_s=c["final_reserve_s"],
                    )
                    phase_s["window_s"] += wres["wall_s"]
                    op_gdelta = 0
                    if wres["ok"]:
                        # Add all stitched window variants into Diversity Archive!
                        for st_aig, st_aag, sand, slev, widx in wres.get("all_stitched", []):
                            archive.add(op_name, f"g{gen}_{op_name}_w{widx}", st_aig, st_aag, sand, slev, gen)
                        archive.add(op_name, f"g{gen}_{op_name}_best", wres["best_aig"], wres["best_aag"],
                                    wres["best_and"], wres["best_lev"], gen)
                        gd = maybe_update_best(wres["best_aig"], wres["best_aag"], wres["best_and"], wres["best_lev"], op_name)
                        op_gdelta += gd

                        # 9B: Adaptive post-Window SatRAR if Window broke Global Best!
                        slim = srar_sched.decide_budget("window", gen, gd > 0, empty_gens, is_large)
                        if slim > 0 and (deadline - time.monotonic()) > c["final_reserve_s"] + 25:
                            ws_aag = gdir / f"lns_{op_name}/post_srar.aag"
                            ws_aig = gdir / f"lns_{op_name}/post_srar.aig"
                            sres = run_satrar(
                                satrar_bin, abc_bin, best_aag, ws_aag,
                                seed=args.seed * 1000 + gen * 97 + 13, limit_s=slim,
                                satrar_mode="stall_lookahead", pair_probes=16, stall_rounds=8,
                                dump_hotspots=latest_hotspots,
                            )
                            phase_s["srar_s"] += sres["srar_s"]
                            if ws_aag.is_file():
                                shdr = aag_to_aig(ws_aag, ws_aig)
                                _, cout, _ = run_abc(abc_bin, f"&cec {gen_base_aig} {ws_aig}; &read {ws_aig}; &ps; quit", timeout=90)
                                cps = parse_ps(cout)
                                sgd = 0
                                if "Networks are equivalent." in cout and cps:
                                    archive.add("win_srar", f"g{gen}_win_srar", ws_aig, ws_aag, cps[-1][0], cps[-1][1], gen)
                                    sgd = maybe_update_best(ws_aig, ws_aag, cps[-1][0], cps[-1][1], "satrar")
                                    op_gdelta += sgd
                                srar_sched.update("window", wres["best_and"] - shdr["A"], sgd, sres["srar_s"], gen)

                    print(
                        f"  [{name} g{gen:02d} LNS-{op_name:8s} sh={shift_val:.1f}] "
                        f"wins={wres.get('improved_wins',0)}/{wres.get('windows',0)} "
                        f"res={wres.get('best_and','-')} ({wres['wall_s']:.1f}s) | gdelta=-{op_gdelta} best={best_and}",
                        flush=True,
                    )
                    ucb.update(op_name, op_gdelta, time.monotonic() - t_op)
                    gen_events.append({"op": op_name, "gdelta": op_gdelta, "best_and": best_and, "wall_s": wres["wall_s"]})

                # ---- Operator 5: 9G SAT-Generated Diverse Choice Parents ----
                elif op_name == "sat_parents":
                    t_op = time.monotonic()
                    sp_lim = min(c["srar_fast_s"] + 8, max(10, int(deadline - time.monotonic() - c["final_reserve_s"] - 30)))
                    sp_res = run_sat_diverse_parents(
                        satrar_bin, abc_bin, best_aig, best_aag, gdir / "sat_parents",
                        seed=args.seed * 1000 + gen * 41, limit_s=sp_lim,
                        deadline=deadline, reserve_s=c["final_reserve_s"],
                    )
                    sp_wall = time.monotonic() - t_op
                    phase_s["srar_s"] += sp_wall
                    op_gdelta = 0
                    for r in sp_res:
                        archive.add(r["tag"], f"g{gen}_{r['tag']}", r["aig"], r["aag"], r["and"], r["lev"], gen, is_escape=True)
                        op_gdelta += maybe_update_best(r["aig"], r["aag"], r["and"], r["lev"], "sat_parents")
                        if r["hotspots"].is_file():
                            shutil.copy2(r["hotspots"], latest_hotspots)
                    print(
                        f"  [{name} g{gen:02d} SAT-PARENTS({sp_wall:.1f}s)] "
                        + ", ".join(f"{r['tag']}={r['and']}@{r['lev']}" for r in sp_res)
                        + f" | best={best_and}",
                        flush=True,
                    )
                    ucb.update("sat_parents", op_gdelta, sp_wall)
                    gen_events.append({"op": "sat_parents", "gdelta": op_gdelta, "best_and": best_and})

            # ---- Always End Generation with 9C+9D Multi-View Diversity-Aware Choice Fusion ----
            rem = deadline - time.monotonic()
            if rem > c["final_reserve_s"] + 25:
                archive.prune_stratified(best_and)
                max_p = 6 if args.ablation_mode == "adaptive_only" else c["max_parents"]
                chosen_parents, avg_div = archive.select_choice_parents(best_sha, best_and, max_p)
                if len(chosen_parents) >= 2:
                    csub = gdir / "choice_multiview"
                    csub.mkdir(parents=True, exist_ok=True)
                    store_cmds = "; ".join(f"read_aiger {e.aig_path}; fraig_store" for e in chosen_parents)
                    # Rotate 4 of 5 views (always include K4, F2, F3 + alternate DCH / MFS2)
                    views_this_gen = CHOICE_VIEWS[:3] + [CHOICE_VIEWS[3 if gen % 2 == 1 else 4]]
                    if args.ablation_mode == "adaptive_only":
                        views_this_gen = [CHOICE_VIEWS[0], CHOICE_VIEWS[4]]

                    best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = 10**9, -1, None, ""
                    ch_total_s = 0.0
                    for vname, vcmd in views_this_gen:
                        if (deadline - time.monotonic()) <= c["final_reserve_s"] + 15:
                            break
                        eaig = csub / f"01_ch_{vname}.aig"
                        _, cout, edt = run_abc(
                            abc_bin,
                            f"{store_cmds}; {vcmd}; &ps; &write {eaig}; &cec {gen_base_aig} {eaig}; quit",
                            timeout=clamp_timeout(deadline, 150, c["final_reserve_s"]),
                        )
                        ch_total_s += edt
                        cps = parse_ps(cout)
                        if "Networks are equivalent." in cout and eaig.is_file() and cps:
                            vand, vlev = cps[-1]
                            # Store every distinct valid view into Archive for recursive Choice Fusion!
                            if vand <= int(best_and * 1.015):
                                archive.add(f"choice_{vname}", f"g{gen}_ch_{vname}", eaig, None, vand, vlev, gen)
                            if vand < best_ch_and:
                                best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = vand, vlev, eaig, vname
                    phase_s["choice_s"] += ch_total_s

                    ch_gd = 0
                    if best_ch_aig is not None:
                        ch_aag = csub / "01_ch_best.aag"
                        aig_to_aag(best_ch_aig, ch_aag)
                        ch_gd = maybe_update_best(best_ch_aig, ch_aag, best_ch_and, best_ch_lev, "choice")

                        # 9B: Adaptive SatRAR after Choice ONLY if Choice broke Global Best (or stall wake-up)
                        slim = srar_sched.decide_budget("choice", gen, ch_gd > 0, empty_gens, is_large)
                        if slim > 0 and (deadline - time.monotonic()) > c["final_reserve_s"] + 25:
                            cs_aag = csub / "02_srar.aag"
                            cs_aig = csub / "02_srar.aig"
                            cp_aig = csub / "03_pol.aig"
                            cp_aag = csub / "03_pol.aag"
                            sres = run_satrar(
                                satrar_bin, abc_bin, ch_aag, cs_aag,
                                seed=args.seed * 1000 + gen * 100 + 77, limit_s=slim,
                                satrar_mode="stall_lookahead", pair_probes=16, stall_rounds=8,
                                dump_hotspots=latest_hotspots,
                            )
                            phase_s["srar_s"] += sres["srar_s"]
                            shdr = aag_to_aig(cs_aag if cs_aag.is_file() else ch_aag, cs_aig)
                            _, pout, pol_s = run_abc(
                                abc_bin,
                                f"&read {cs_aig}; {LIGHT_CLEANUP}; &ps; &write {cp_aig}; &cec {gen_base_aig} {cp_aig}; quit",
                                timeout=clamp_timeout(deadline, 150, c["final_reserve_s"]),
                            )
                            phase_s["polish_s"] += pol_s
                            pps = parse_ps(pout)
                            sgd = 0
                            if "Networks are equivalent." in pout and cp_aig.is_file() and pps:
                                aig_to_aag(cp_aig, cp_aag)
                                archive.add("choice_srar", f"g{gen}_ch_srar", cp_aig, cp_aag, pps[-1][0], pps[-1][1], gen)
                                sgd = maybe_update_best(cp_aig, cp_aag, pps[-1][0], pps[-1][1], "satrar")
                            srar_sched.update("choice", best_ch_and - shdr["A"], sgd, sres["srar_s"], gen)

                    print(
                        f"  [{name} g{gen:02d} CHOICE-MV({len(chosen_parents)}p, div={avg_div:.3f}, best={best_ch_tag})] "
                        f"ch={best_ch_and}@{best_ch_lev}({ch_total_s:.1f}s) | gdelta=-{ch_gd} best={best_and} dg={dg_and}@{dg_lev}",
                        flush=True,
                    )
                    gen_events.append({
                        "op": f"choice_{best_ch_tag}", "parents": len(chosen_parents),
                        "avg_div": avg_div, "choice_and": best_ch_and, "gdelta": ch_gd, "best_and": best_and,
                    })

            gen_delta = gen_start_and - best_and
            empty_gens = 0 if gen_delta > 0 else (empty_gens + 1)
            elapsed_now = time.monotonic() - t_start
            gen_logs.append({
                "gen": gen, "elapsed_s": round(elapsed_now, 2),
                "gen_start_and": gen_start_and, "gen_end_best_and": best_and,
                "gen_delta": gen_delta, "dg_and": dg_and, "dg_lev": dg_lev,
                "archive_size": len(archive.entries), "events": gen_events,
            })
            print(
                f"--- [{name} g{gen:02d} SUMMARY] t={elapsed_now:.1f}s | {gen_start_and} -> {best_and} "
                f"(gen_delta=-{gen_delta}, saved_vs_start=-{start_and-best_and}, dg={dg_and}@{dg_lev}, arch={len(archive.entries)}) ---",
                flush=True,
            )

        # ---- Final Independent End-to-End Golden &cec against Original .bench ----
        fin_aig = cdir / "final_verify.aig"
        fin_hdr = aag_to_aig(best_aag, fin_aig)
        _, fout, _ = run_abc(abc_bin, f"&cec {orig_aig} {fin_aig}; &read {fin_aig}; &ps; quit", timeout=300)
        (cdir / "final_cec.log").write_text(fout, encoding="utf-8")
        final_cec_ok = "Networks are equivalent." in fout
        fps = parse_ps(fout)
        if fps:
            best_and, best_lev = fps[-1]

        dg_fin_aig = cdir / "final_dg_verify.aig"
        dg_hdr = aag_to_aig(dg_aag, dg_fin_aig)
        _, dg_out, _ = run_abc(abc_bin, f"&cec {orig_aig} {dg_fin_aig}; &read {dg_fin_aig}; &ps; quit", timeout=300)
        (cdir / "final_dg_cec.log").write_text(dg_out, encoding="utf-8")
        dg_cec_ok = "Networks are equivalent." in dg_out
        if not final_cec_ok or not dg_cec_ok:
            any_cec_failed = True

        wall_s = round(time.monotonic() - t_start, 2)
        rec = {
            "circuit": name,
            "start_mode": args.start_mode,
            "ablation_mode": args.ablation_mode,
            "seed": args.seed,
            "orig_and": orig_and, "orig_lev": orig_lev,
            "start_and": start_and, "start_lev": start_lev,
            "best_and": best_and, "best_lev": best_lev, "best_latches": fin_hdr["L"],
            "dg_and": dg_and, "dg_lev": dg_lev, "dg_latches": dg_hdr["L"],
            "delta_vs_start": start_and - best_and,
            "pct_vs_orig": round(100.0 * (orig_and - best_and) / orig_and, 2),
            "wall_s": wall_s,
            "gens": gen,
            "final_cec_ok": final_cec_ok,
            "dg_cec_ok": dg_cec_ok,
            "phase_s": {k: round(v, 2) for k, v in phase_s.items()},
            "op_gains": op_gains,
            "ucb_counts": ucb.counts,
            "srar_ema": {k: round(v, 3) for k, v in srar_sched.ema_rate.items()},
            "best_aag": str(best_aag),
            "dg_aag": str(dg_aag),
            "generations": gen_logs,
        }
        all_summaries.append(rec)
        (out_root / "summary.json").write_text(json.dumps({"results": all_summaries}, indent=2), encoding="utf-8")
        print(
            f"*** [{name}] STAGE 9 DONE: {start_and} -> {best_and}(lev={best_lev}) "
            f"[saved=-{start_and-best_and}, vs_orig=-{rec['pct_vs_orig']:.2f}%] "
            f"dg={dg_and}(lev={dg_lev}) | gens={gen} wall={wall_s:.1f}s "
            f"| CEC(best={final_cec_ok}, dg={dg_cec_ok}) | op_gains={op_gains} ***",
            flush=True,
        )

    print(f"\nALL DONE. Summary written to {out_root / 'summary.json'} (any_cec_failed={any_cec_failed})")
    return 1 if any_cec_failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
