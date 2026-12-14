#!/usr/bin/env python3
"""Stage 8H Evolutionary Compression Pipeline:
  - EPFL mockturtle orthogonal kicks (XAG exact 4-NPN, XMG XOR+MAJ exact 4-NPN,
    MIG algebraic + exact 4-NPN, AIG Windowed Exact + Bi-Decomposition)
  - Drops always-timeout deepsyn_I1
  - UCB1 adaptive kick scheduler (CBTune-inspired) selecting a 5-way parallel slate
    each generation (guaranteed >=2 mockturtle + >=2 ABC arms for structural diversity)
  - Fixed multi-extractor Choice Network (if4_a, if4_mfs2, if4_fx — all choice-safe!)
    with Best-Parent Guard
  - Top-2 SatRAR-AIG 8-thread harvest (`--max-pair-probes 16`) + reserved `&rrr2`
  - Strict incremental + independent final golden official UC Berkeley ABC `&cec`
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import math
import os
import re
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path("/Users/ethan/Desktop/EdaLab")
sys.path.insert(0, str(ROOT / "satrar-circuit-v2/scripts"))
from abc_aig_extreme_sweep import aig_to_aag
from stage8g_evolve import aag_to_aig, parse_ps, run_abc, run_satrar_greedy, FAST_COLLAPSE, DEEP_POLISH

ABC = Path(
    os.environ.get(
        "SATRAR_ABC_EXE",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/berkeley-abc/abc",
    )
)
MOCKTURTLE_KICK = Path(
    os.environ.get(
        "SATRAR_MOCKTURTLE_KICK",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/mockturtle_kick",
    )
)
OUT_ROOT = ROOT / "satrar-circuit-v2/results/stage8h_mockturtle_ucb_20261214"
OUT_ROOT.mkdir(parents=True, exist_ok=True)

# 8 diverse arms: 4 EPFL mockturtle (XAG/XMG/MIG/Window-Exact) + 4 fast ABC kicks (no deepsyn_I1!)
KICK_ARMS: list[dict] = [
    {"name": "mt_win_exact",   "family": "mockturtle", "kind": "mt",  "mode": "win_exact"},
    {"name": "mt_xag_npn",     "family": "mockturtle", "kind": "mt",  "mode": "xag_npn"},
    {"name": "mt_xmg_npn",     "family": "mockturtle", "kind": "mt",  "mode": "xmg_npn"},
    {"name": "mt_mig_alg",     "family": "mockturtle", "kind": "mt",  "mode": "mig_alg"},
    {"name": "if4_sop_fx",     "family": "abc",        "kind": "abc", "cmd": "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2"},
    {"name": "refactor_N15_z", "family": "abc",        "kind": "abc", "cmd": "&put; refactor -N 15 -z; rewrite -z; balance; refactor -N 15 -z; dc2; &get; &fraig; &dc2"},
    {"name": "mfs2_K4_W8_ed",  "family": "abc",        "kind": "abc", "cmd": "&put; if -K 4 -a; mfs2 -W 8 -M 800 -L 120 -e -d; strash; fraig; dc2; &get; &fraig; &dc2"},
    {"name": "synch2_resub",   "family": "abc",        "kind": "abc", "cmd": "&synch2; &dc2; &dc3; &resub -K 16 -N 3 -l; &dc2"},
]

# Starting directly from our Stage 8G certified all-time best records!
CASES = [
    {
        "name": "b17",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
        "orig_aig": 27567,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8g_evolve_20261213/b17/b17_stage8g_best.aag",
        "budget_s": 360,
        "srar_cap_s": 35,
        "rrr2_cap_s": 50,
        "kick_timeout_s": 45,
        "final_reserve_s": 20,
    },
    {
        "name": "b18",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
        "orig_aig": 81710,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8g_evolve_20261213/b18/b18_stage8g_best.aag",
        "budget_s": 600,
        "srar_cap_s": 55,
        "rrr2_cap_s": 80,
        "kick_timeout_s": 60,
        "final_reserve_s": 40,
    },
    {
        "name": "b19",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
        "orig_aig": 163520,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8g_evolve_20261213/b19/b19_stage8g_best.aag",
        "budget_s": 900,
        "srar_cap_s": 75,
        "rrr2_cap_s": 100,
        "kick_timeout_s": 75,
        "final_reserve_s": 100,
    },
]


@dataclass
class ArmStat:
    name: str
    family: str
    pulls: int = 0
    total_reward: float = 0.0
    total_gates_saved: int = 0
    failures: int = 0
    last_reward: float = 0.0

    def mean(self) -> float:
        return self.total_reward / self.pulls if self.pulls > 0 else 0.0

    def ucb(self, total_pulls: int, c_explore: float = 0.85) -> float:
        if self.pulls == 0:
            return 1e9
        return self.mean() + c_explore * math.sqrt(math.log(max(2, total_pulls + 1)) / self.pulls)


class UcbKickScheduler:
    """UCB1 scheduler selecting a balanced 5-arm slate (>=2 mockturtle + >=2 ABC)."""

    def __init__(self, arms: list[dict], slate_size: int = 5, c_explore: float = 0.85):
        self.arm_defs = {a["name"]: a for a in arms}
        self.stats = {a["name"]: ArmStat(a["name"], a["family"]) for a in arms}
        self.slate_size = slate_size
        self.c_explore = c_explore
        self.total_pulls = 0

    def select_slate(self) -> list[dict]:
        mt_arms = [a for a in self.arm_defs.values() if a["family"] == "mockturtle"]
        abc_arms = [a for a in self.arm_defs.values() if a["family"] == "abc"]
        key_fn = lambda a: (self.stats[a["name"]].ucb(self.total_pulls, self.c_explore), -self.stats[a["name"]].pulls)
        mt_sorted = sorted(mt_arms, key=key_fn, reverse=True)
        abc_sorted = sorted(abc_arms, key=key_fn, reverse=True)

        chosen: list[dict] = []
        chosen_names: set[str] = set()
        # Guarantee at least 2 mockturtle + 2 ABC arms in every generation's parallel slate
        for a in mt_sorted[:2] + abc_sorted[:2]:
            chosen.append(a)
            chosen_names.add(a["name"])
        remaining = [a for a in self.arm_defs.values() if a["name"] not in chosen_names]
        remaining.sort(key=key_fn, reverse=True)
        for a in remaining:
            if len(chosen) >= self.slate_size:
                break
            chosen.append(a)
        return chosen

    def update(self, name: str, reward: float, gates_saved: int = 0, failed: bool = False) -> None:
        st = self.stats[name]
        st.pulls += 1
        st.total_reward += reward
        st.total_gates_saved += max(0, gates_saved)
        st.last_reward = reward
        if failed:
            st.failures += 1
        self.total_pulls += 1

    def snapshot(self) -> list[dict]:
        out = []
        for name, st in self.stats.items():
            out.append({
                "name": name,
                "family": st.family,
                "pulls": st.pulls,
                "mean_reward": round(st.mean(), 4),
                "ucb": round(st.ucb(self.total_pulls, self.c_explore), 4) if st.pulls > 0 else "INF",
                "gates_saved": st.total_gates_saved,
                "failures": st.failures,
            })
        return out


def run_arm_kick_and_precollapse(
    base_aig: Path, base_aag: Path, base_and: int, arm: dict, kdir: Path, timeout_s: int
) -> dict:
    kdir.mkdir(parents=True, exist_ok=True)
    kname = arm["name"]
    kick_aig = kdir / "01_kick.aig"
    kick_aag = kdir / "01_kick.aag"

    if arm["kind"] == "mt":
        t0 = time.monotonic()
        try:
            p = subprocess.run(
                [str(MOCKTURTLE_KICK), "--mode", arm["mode"], "--input", str(base_aag), "--output", str(kick_aag)],
                capture_output=True, text=True, timeout=timeout_s,
            )
            dt = time.monotonic() - t0
            mt_log = p.stdout + "\n" + p.stderr
            (kdir / "01_mt.log").write_text(mt_log, encoding="utf-8")
            if p.returncode != 0 or not kick_aag.is_file():
                return {"name": kname, "family": arm["family"], "ok": False, "kick_s": round(dt, 2), "err": mt_log[:120]}
            hdr = aag_to_aig(kick_aag, kick_aig)
            kick_and = hdr["A"]
        except subprocess.TimeoutExpired:
            return {"name": kname, "family": arm["family"], "ok": False, "kick_s": round(time.monotonic() - t0, 2), "err": "TIMEOUT"}

        # Pre-collapse + immediate official ABC &cec verification!
        tmp_col = kdir / "01b_collapse.aig"
        collapse_cmd = FAST_COLLAPSE if kick_and > base_and else "&dc2"
        _, cout, cdt = run_abc(
            f"&read {kick_aig}; &ps; {collapse_cmd}; &ps; &write {tmp_col}; &cec {base_aig} {tmp_col}; quit",
            timeout=120,
        )
        (kdir / "01b_collapse.log").write_text(cout, encoding="utf-8")
        cps = parse_ps(cout)
        cec_ok = "Networks are equivalent." in cout
        if not (cec_ok and tmp_col.is_file() and cps):
            return {"name": kname, "family": arm["family"], "ok": False, "kick_s": round(dt, 2), "err": "CEC_FAIL"}
        col_and, col_lev = cps[-1]
        col_aig = tmp_col
        col_aag = kdir / "01b_collapse.aag"
        aig_to_aag(col_aig, col_aag)
        return {
            "name": kname, "family": arm["family"], "ok": True,
            "kick_and": kick_and, "kick_s": round(dt, 2),
            "col_aig": col_aig, "col_aag": col_aag,
            "col_and": col_and, "col_lev": col_lev, "col_s": round(cdt, 2),
        }

    # Classic/GIA ABC kick arm
    rc, out, dt = run_abc(
        f"&read {base_aig}; &ps; {arm['cmd']}; &ps; &write {kick_aig}; &cec {base_aig} {kick_aig}; quit",
        timeout=timeout_s,
    )
    (kdir / "01_kick.log").write_text(out, encoding="utf-8")
    ps = parse_ps(out)
    cec_ok = "Networks are equivalent." in out
    kick_and, kick_lev = ps[-1] if len(ps) >= 2 else (-1, -1)
    if not (cec_ok and kick_aig.is_file() and kick_and > 0):
        return {"name": kname, "family": arm["family"], "ok": False, "kick_s": round(dt, 2), "err": "ABC_FAIL"}

    col_aig = kick_aig
    col_and, col_lev = kick_and, kick_lev
    col_s = 0.0
    if kick_and > base_and:
        tmp_col = kdir / "01b_collapse.aig"
        _, cout, cdt = run_abc(
            f"&read {kick_aig}; &ps; {FAST_COLLAPSE}; &ps; &write {tmp_col}; &cec {base_aig} {tmp_col}; quit",
            timeout=120,
        )
        (kdir / "01b_collapse.log").write_text(cout, encoding="utf-8")
        col_s = cdt
        cps = parse_ps(cout)
        if "Networks are equivalent." in cout and tmp_col.is_file() and cps and cps[-1][0] < kick_and:
            col_aig = tmp_col
            col_and, col_lev = cps[-1]

    aig_to_aag(col_aig, kick_aag)
    return {
        "name": kname, "family": arm["family"], "ok": True,
        "kick_and": kick_and, "kick_s": round(dt, 2),
        "col_aig": col_aig, "col_aag": kick_aag,
        "col_and": col_and, "col_lev": col_lev, "col_s": round(col_s, 2),
    }


def compute_arm_reward(base_and: int, final_and: int, elapsed_s: float, ok: bool) -> float:
    """Normalized UCB1 reward combining gate-reduction rate + Choice-parent quality."""
    if not ok or final_and <= 0:
        return 0.0
    delta = base_and - final_and
    # Normalize reduction relative to circuit size (0.1% reduction = 1.0 base points), scaled by speed
    pct_gain = 100.0 * max(0, delta) / max(1, base_and)
    speed_factor = 1.0 / (1.0 + elapsed_s / 30.0)
    gain_score = min(2.5, (pct_gain * 12.0) * (0.5 + 0.5 * speed_factor))
    # Diversity / Choice-parent viability bonus if within +1.0% of base
    ratio = (final_and - base_and) / max(1, base_and)
    if ratio <= 0.0:
        viability = 0.55
    elif ratio <= 0.005:
        viability = 0.35
    elif ratio <= 0.010:
        viability = 0.20
    else:
        viability = 0.05
    return round(gain_score + viability, 4)


def run_circuit(c: dict, all_summaries: list[dict]) -> dict:
    name = c["name"]
    cdir = OUT_ROOT / name
    cdir.mkdir(parents=True, exist_ok=True)

    orig_aig = cdir / "orig_golden.aig"
    run_abc(f"read_bench {c['orig_bench']}; strash; &get; &write {orig_aig}; quit", timeout=180)
    assert orig_aig.is_file(), f"Failed creating golden orig.aig for {name}"

    best_aag = cdir / f"{name}_stage8h_best.aag"
    best_aig = cdir / f"{name}_stage8h_best.aig"
    shutil.copy2(c["input_aag"], best_aag)
    start_hdr = aag_to_aig(best_aag, best_aig)
    start_and = start_hdr["A"]
    best_and = start_and
    best_lev = -1
    pure_no_rrr2_best = start_and

    scheduler = UcbKickScheduler(KICK_ARMS, slate_size=5, c_explore=0.85)
    archive: list[tuple[str, str, Path, int]] = [("base", f"start_{start_and}", best_aig, start_and)]

    t_start = time.monotonic()
    deadline = t_start + c["budget_s"]
    gen = 0
    gen_logs = []

    print(
        f"\n================ [{name}] Stage 8H (mockturtle + UCB1) START budget={c['budget_s']}s "
        f"start={start_and} (orig={c['orig_aig']}) ================",
        flush=True,
    )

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

        rrr2_reserve = c["rrr2_cap_s"] + 45
        choice_reserve = 55

        # --- Step 1: UCB1 selects 5-arm parallel slate (>=2 mockturtle + >=2 ABC) ---
        slate = scheduler.select_slate()
        t_kicks = time.monotonic()
        kick_results = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(slate)) as ex:
            futs = [
                ex.submit(
                    run_arm_kick_and_precollapse,
                    gen_base_aig, gen_base_aag, gen_start_and, arm, gdir / f"k_{arm['name']}",
                    c["kick_timeout_s"],
                )
                for arm in slate
            ]
            for fut in futs:
                kick_results.append(fut.result())
        par_kick_s = time.monotonic() - t_kicks
        print(
            f"[{name} g{gen:02d} UCB-SLATE({par_kick_s:.1f}s)] "
            + ", ".join(
                f"{r['name']}={r['kick_and']}->{r['col_and']}({r['kick_s']}+{r['col_s']}s)"
                if r["ok"] else f"{r['name']}=FAIL({r.get('err','')})"
                for r in kick_results
            ),
            flush=True,
        )

        # Immediately adopt any kick whose pre-collapsed output already beats best_and!
        valid_kicks = sorted([r for r in kick_results if r["ok"]], key=lambda r: r["col_and"])
        for r in valid_kicks:
            if r["col_and"] < best_and:
                best_and = r["col_and"]
                best_lev = r["col_lev"]
                if r["col_and"] < pure_no_rrr2_best:
                    pure_no_rrr2_best = r["col_and"]
                shutil.copy2(r["col_aag"], best_aag)
                shutil.copy2(r["col_aig"], best_aig)

        # Track per-arm best outcome for UCB1 reward update after Top-2 harvest
        arm_best_and: dict[str, int] = {}
        arm_elapsed: dict[str, float] = {}
        for r in kick_results:
            arm_elapsed[r["name"]] = r["kick_s"] + r.get("col_s", 0.0)
            if r["ok"]:
                arm_best_and[r["name"]] = r["col_and"]

        gen_pool: list[tuple[str, str, Path, int]] = [("base", f"g{gen}_base", gen_base_aig, gen_start_and)]
        # Non-harvested collapsed kicks within +1.2% enter Choice pool as diverse parents!
        for r in valid_kicks[2:]:
            if r["col_and"] <= int(best_and * 1.012):
                gen_pool.append((r["name"], f"g{gen}_{r['name']}_col", r["col_aig"], r["col_and"]))

        # --- Step 2: Harvest ONLY Top 2 Kicks (with SatRAR 8-thread + --max-pair-probes 16) ---
        for rank_idx, kr in enumerate(valid_kicks[:2], 1):
            rem = deadline - time.monotonic()
            avail_for_harvest = rem - c["final_reserve_s"] - choice_reserve - (rrr2_reserve if rem > rrr2_reserve + 90 else 0)
            if avail_for_harvest < 15:
                break
            kname = kr["name"]
            if kr["col_and"] > int(best_and * 1.015):
                print(f"  [{name} g{gen:02d} {kname:15s}] skipped harvest (col={kr['col_and']} > +1.5%)", flush=True)
                continue
            kdir = gdir / f"k_{kname}"
            srar_aag = kdir / "02_srar.aag"
            srar_aig = kdir / "02_srar.aig"
            pol_aig = kdir / "03_pol.aig"
            pol_aag = kdir / "03_pol.aag"

            srar_lim = int(min(c["srar_cap_s"], max(12, avail_for_harvest - 10)))
            srar_res = run_satrar_greedy(kr["col_aag"], srar_aag, seed=gen * 100 + rank_idx * 17, limit_s=srar_lim, pair_probes=16)
            (kdir / "02_srar.log").write_text(srar_res["log"], encoding="utf-8")
            hdr = aag_to_aig(srar_aag if srar_aag.is_file() else kr["col_aag"], srar_aig)
            srar_and = hdr["A"]

            _, pout, pol_s = run_abc(
                f"&read {srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {pol_aig}; &cec {gen_base_aig} {pol_aig}; quit",
                timeout=180,
            )
            (kdir / "03_pol.log").write_text(pout, encoding="utf-8")
            pps = parse_ps(pout)
            pol_and, pol_lev = pps[-1] if pps else (srar_and, -1)
            cec_ok = "Networks are equivalent." in pout
            arm_elapsed[kname] += srar_res["srar_s"] + pol_s
            if cec_ok and pol_aig.is_file():
                aig_to_aag(pol_aig, pol_aag)
                gen_pool.append((kname, f"g{gen}_{kname}", pol_aig, pol_and))
                arm_best_and[kname] = min(arm_best_and.get(kname, 10**9), pol_and)
                if pol_and < pure_no_rrr2_best:
                    pure_no_rrr2_best = pol_and
                if pol_and < best_and:
                    best_and = pol_and
                    best_lev = pol_lev
                    shutil.copy2(pol_aag, best_aag)
                    shutil.copy2(pol_aig, best_aig)
            gen_events.append({
                "step": kname, "family": kr["family"],
                "kick_and": kr["kick_and"], "col_and": kr["col_and"],
                "srar_and": srar_and, "srar_delta": kr["col_and"] - srar_and, "srar_s": srar_res["srar_s"],
                "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                "cec_inc_ok": cec_ok, "best_and": best_and,
                "opt_line": srar_res["opt_line"], "hist_line": srar_res["hist_line"],
            })
            print(
                f"  [{name} g{gen:02d} TOP{rank_idx} {kname:14s}] col={kr['col_and']} -> srar={srar_and}(-{kr['col_and']-srar_and}, {srar_res['srar_s']:4.1f}s) "
                f"-> pol={pol_and}(lev={pol_lev}, {pol_s:4.1f}s) | best={best_and} | cec={cec_ok}",
                flush=True,
            )

        # Update UCB1 rewards for every pulled arm in this generation
        for r in kick_results:
            aname = r["name"]
            if not r["ok"]:
                scheduler.update(aname, reward=0.0, gates_saved=0, failed=True)
            else:
                fin_and = arm_best_and.get(aname, r["col_and"])
                rew = compute_arm_reward(gen_start_and, fin_and, arm_elapsed.get(aname, 1.0), True)
                scheduler.update(aname, reward=rew, gates_saved=max(0, gen_start_and - fin_and), failed=False)

        # --- Step 3: Multi-Extractor Choice Network (all 3 extractors are choice-safe!) ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 25:
            cand_pool = list(gen_pool) + [a for a in archive if a[2].is_file()]
            cand_pool = [x for x in cand_pool if x[2].is_file() and x[3] <= int(best_and * 1.012)]
            cand_pool.sort(key=lambda x: x[3])
            chosen_parents: list[tuple[str, str, Path, int]] = []
            seen_paths: set[str] = set()
            seen_fams: set[str] = set()
            chosen_parents.append(("best", f"g{gen}_curbest", best_aig, best_and))
            seen_paths.add(str(best_aig))
            for fam, tag, ppath, pand in cand_pool:
                if len(chosen_parents) >= 6:
                    break
                if str(ppath) in seen_paths:
                    continue
                if fam in seen_fams and len(chosen_parents) >= 4:
                    continue
                chosen_parents.append((fam, tag, ppath, pand))
                seen_paths.add(str(ppath))
                seen_fams.add(fam)

            if len(chosen_parents) >= 2:
                best_parent_and = min(x[3] for x in chosen_parents)
                csub = gdir / "choice_crossover"
                csub.mkdir(parents=True, exist_ok=True)
                store_cmds = "; ".join(f"read_aiger {p}; fraig_store" for _, _, p, _ in chosen_parents)

                best_ch_and = 10**9
                best_ch_lev = -1
                best_ch_aig: Path | None = None
                best_ch_tag = ""
                ch_total_s = 0.0
                for ename, ecmd in [
                    ("if4_a",    f"fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                    ("if4_mfs2", f"fraig_restore; if -K 4 -a; mfs2 -W 4 -M 500 -e -d; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                    ("if4_fx",   f"fraig_restore; if -K 4 -a; sop; fx; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                ]:
                    eaig = csub / f"01_choice_{ename}.aig"
                    _, cout, edt = run_abc(
                        f"{store_cmds}; {ecmd}; &ps; &write {eaig}; &cec {gen_base_aig} {eaig}; quit",
                        timeout=180,
                    )
                    (csub / f"01_choice_{ename}.log").write_text(cout, encoding="utf-8")
                    ch_total_s += edt
                    cps = parse_ps(cout)
                    if "Networks are equivalent." in cout and eaig.is_file() and cps:
                        eand, elev = cps[-1]
                        if eand < best_ch_and:
                            best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = eand, elev, eaig, ename

                if best_ch_aig is not None and best_ch_and <= best_parent_and:
                    ch_aag = csub / "01_choice.aag"
                    ch_srar_aag = csub / "02_srar.aag"
                    ch_srar_aig = csub / "02_srar.aig"
                    ch_pol_aig = csub / "03_pol.aig"
                    ch_pol_aag = csub / "03_pol.aag"
                    aig_to_aag(best_ch_aig, ch_aag)
                    rem2 = deadline - time.monotonic()
                    srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 15)))
                    srar_res = run_satrar_greedy(ch_aag, ch_srar_aag, seed=gen * 100 + 77, limit_s=srar_lim, pair_probes=16)
                    (csub / "02_srar.log").write_text(srar_res["log"], encoding="utf-8")
                    hdr = aag_to_aig(ch_srar_aag if ch_srar_aag.is_file() else ch_aag, ch_srar_aig)
                    _, pout, pol_s = run_abc(
                        f"&read {ch_srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {ch_pol_aig}; &cec {gen_base_aig} {ch_pol_aig}; quit",
                        timeout=180,
                    )
                    (csub / "03_pol.log").write_text(pout, encoding="utf-8")
                    pps = parse_ps(pout)
                    pol_and, pol_lev = pps[-1] if pps else (hdr["A"], -1)
                    pol_cec = "Networks are equivalent." in pout
                    if pol_cec and ch_pol_aig.is_file():
                        aig_to_aag(ch_pol_aig, ch_pol_aag)
                        archive.append(("choice", f"g{gen}_choice", ch_pol_aig, pol_and))
                        if pol_and < pure_no_rrr2_best:
                            pure_no_rrr2_best = pol_and
                        if pol_and < best_and:
                            best_and = pol_and
                            best_lev = pol_lev
                            shutil.copy2(ch_pol_aag, best_aag)
                            shutil.copy2(ch_pol_aig, best_aig)
                    gen_events.append({
                        "step": f"choice_{best_ch_tag}", "parents": len(chosen_parents),
                        "choice_and": best_ch_and, "choice_s": round(ch_total_s, 2),
                        "srar_and": hdr["A"], "srar_delta": best_ch_and - hdr["A"], "srar_s": srar_res["srar_s"],
                        "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                        "cec_inc_ok": pol_cec, "best_and": best_and, "hist_line": srar_res["hist_line"],
                    })
                    print(
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}p,{best_ch_tag:8s})] choice={best_ch_and}({ch_total_s:4.1f}s) "
                        f"-> srar={hdr['A']}(-{best_ch_and-hdr['A']}, {srar_res['srar_s']:4.1f}s) "
                        f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} | cec={pol_cec}",
                        flush=True,
                    )
                else:
                    print(
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}p) GUARD] skipped harvest "
                        f"(choice={best_ch_and} > best_parent={best_parent_and}, {ch_total_s:.1f}s)",
                        flush=True,
                    )
                    gen_events.append({
                        "step": "choice_guarded", "parents": len(chosen_parents),
                        "choice_and": best_ch_and, "best_parent_and": best_parent_and, "choice_s": round(ch_total_s, 2),
                    })

        # --- Step 4: Reserved Bounded &rrr2 + 8-thread SatRAR Harvest ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 40:
            r_cap = int(min(c["rrr2_cap_s"], max(25, rem - c["final_reserve_s"] - 35)))
            rdir = gdir / "rrr2_boost"
            rdir.mkdir(parents=True, exist_ok=True)
            r_in = rdir / "00_in.aig"
            shutil.copy2(best_aig, r_in)
            r_aig = rdir / "01_rrr2.aig"
            r_aag = rdir / "01_rrr2.aag"
            r_srar_aag = rdir / "02_srar.aag"
            r_srar_aig = rdir / "02_srar.aig"
            r_pol_aig = rdir / "03_pol.aig"
            r_pol_aag = rdir / "03_pol.aag"

            rc, rout, r_s = run_abc(
                f"&read {r_in}; &ps; &rrr2 -X 5 -Y 2 -M -1 -e -T {r_cap}; &fraig; &dc2; &ps; "
                f"&write {r_aig}; &cec {r_in} {r_aig}; quit",
                timeout=r_cap + 150,
            )
            (rdir / "01_rrr2.log").write_text(rout, encoding="utf-8")
            rps = parse_ps(rout)
            r_and, r_lev = rps[-1] if len(rps) >= 2 else (-1, -1)
            r_cec = "Networks are equivalent." in rout
            if r_cec and r_aig.is_file() and r_and > 0:
                aig_to_aag(r_aig, r_aag)
                rem2 = deadline - time.monotonic()
                srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 10)))
                srar_res = run_satrar_greedy(r_aag, r_srar_aag, seed=gen * 100 + 99, limit_s=srar_lim, pair_probes=16)
                (rdir / "02_srar.log").write_text(srar_res["log"], encoding="utf-8")
                hdr = aag_to_aig(r_srar_aag if r_srar_aag.is_file() else r_aag, r_srar_aig)
                _, pout, pol_s = run_abc(
                    f"&read {r_srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {r_pol_aig}; &cec {r_in} {r_pol_aig}; quit",
                    timeout=180,
                )
                (rdir / "03_pol.log").write_text(pout, encoding="utf-8")
                pps = parse_ps(pout)
                pol_and, pol_lev = pps[-1] if pps else (hdr["A"], -1)
                pol_cec = "Networks are equivalent." in pout
                if pol_cec and r_pol_aig.is_file():
                    aig_to_aag(r_pol_aig, r_pol_aag)
                    archive.append(("rrr2", f"g{gen}_rrr2", r_pol_aig, pol_and))
                    if pol_and < best_and:
                        best_and = pol_and
                        best_lev = pol_lev
                        shutil.copy2(r_pol_aag, best_aag)
                        shutil.copy2(r_pol_aig, best_aig)
                gen_events.append({
                    "step": "rrr2_boost", "rrr2_and": r_and, "rrr2_s": round(r_s, 2),
                    "srar_and": hdr["A"], "srar_delta": r_and - hdr["A"], "srar_s": srar_res["srar_s"],
                    "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                    "cec_inc_ok": pol_cec, "best_and": best_and, "hist_line": srar_res["hist_line"],
                })
                print(
                    f"  [{name} g{gen:02d} RRR2-BOOST      ] rrr2={r_and}({r_s:4.1f}s) "
                    f"-> srar={hdr['A']}(-{r_and-hdr['A']}, {srar_res['srar_s']:4.1f}s) "
                    f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} | cec={pol_cec}",
                    flush=True,
                )

        # Keep archive top-6 distinct certified AIGs
        for fam, tag, pp, pa in gen_pool:
            if pp.is_file() and pp != gen_base_aig:
                archive.append((fam, tag, pp, pa))
        dedup_arch = {}
        for fam, tag, ap, aa in sorted(archive, key=lambda x: x[3]):
            if str(ap) not in dedup_arch:
                dedup_arch[str(ap)] = (fam, tag, ap, aa)
        archive = list(dedup_arch.values())[:6]

        elapsed_now = time.monotonic() - t_start
        ucb_snap = scheduler.snapshot()
        gen_logs.append({
            "gen": gen, "elapsed_s": round(elapsed_now, 2),
            "gen_start_and": gen_start_and, "gen_end_best_and": best_and,
            "gen_delta": gen_start_and - best_and, "events": gen_events,
            "ucb_table": ucb_snap,
        })
        print(
            f"--- [{name} g{gen:02d} SUMMARY] t={elapsed_now:.1f}s | {gen_start_and} -> {best_and} "
            f"(gen_delta=-{gen_start_and-best_and}, total={best_and-start_and:+d}) ---",
            flush=True,
        )

        cur_rec = {
            "circuit": name, "orig_aig": c["orig_aig"], "start_and": start_and,
            "best_and": best_and, "best_lev": best_lev, "pure_no_rrr2_best": pure_no_rrr2_best,
            "best_aag": str(best_aag), "elapsed_s": round(elapsed_now, 2),
            "ucb_final": ucb_snap, "generations": gen_logs,
        }
        tmp_all = [x for x in all_summaries if x["circuit"] != name] + [cur_rec]
        (OUT_ROOT / "summary.json").write_text(json.dumps(tmp_all, indent=2), encoding="utf-8")

    # Final independent end-to-end official ABC &cec against original .bench golden!
    fin_aig = cdir / "final_verify.aig"
    fin_hdr = aag_to_aig(best_aag, fin_aig)
    _, fout, fcec_s = run_abc(f"&cec {orig_aig} {fin_aig}; &read {fin_aig}; &ps; quit", timeout=300)
    (cdir / "final_cec.log").write_text(fout, encoding="utf-8")
    final_cec_ok = "Networks are equivalent." in fout
    fps = parse_ps(fout)
    if fps:
        best_and, best_lev = fps[-1]
    for tmp in [fin_aig, orig_aig]:
        tmp.unlink(missing_ok=True)

    total_wall = time.monotonic() - t_start
    rec = {
        "circuit": name,
        "orig_aig": c["orig_aig"],
        "start_and": start_and,
        "best_and": best_and,
        "best_lev": best_lev,
        "best_latches": fin_hdr["L"],
        "pure_no_rrr2_best": pure_no_rrr2_best,
        "best_aag": str(best_aag),
        "budget_s": c["budget_s"],
        "elapsed_s": round(total_wall, 2),
        "final_cec_s": round(fcec_s, 2),
        "delta_vs_start": best_and - start_and,
        "reduction_vs_orig_pct": round(100.0 * (c["orig_aig"] - best_and) / c["orig_aig"], 2),
        "final_cec_ok": final_cec_ok,
        "ucb_final": scheduler.snapshot(),
        "generations": gen_logs,
    }
    print(
        f"================ [{name}] Stage 8H DONE in {total_wall:.1f}s | {start_and} -> {best_and} "
        f"(lev={best_lev}, delta={best_and-start_and:+d}, vs orig -{rec['reduction_vs_orig_pct']:.2f}%) "
        f"| FINAL GOLDEN CEC={final_cec_ok} ({fcec_s:.1f}s) ================\n",
        flush=True,
    )
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--circuits", nargs="*", default=["b17", "b18", "b19"])
    args = ap.parse_args()
    assert MOCKTURTLE_KICK.is_file(), f"Missing mockturtle_kick binary: {MOCKTURTLE_KICK}"
    assert ABC.is_file(), f"Missing ABC binary: {ABC}"

    selected = [c for c in CASES if c["name"] in set(args.circuits)]
    all_summaries: list[dict] = []
    for c in selected:
        rec = run_circuit(c, all_summaries)
        all_summaries.append(rec)
        (OUT_ROOT / "summary.json").write_text(json.dumps(all_summaries, indent=2), encoding="utf-8")
    print("ALL STAGE 8H EVOLUTIONARY RUNS COMPLETED!", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
