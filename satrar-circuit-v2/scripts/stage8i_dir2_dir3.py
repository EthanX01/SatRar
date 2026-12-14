#!/usr/bin/env python3
"""Stage 8I: Direction #2 + Direction #3 Combined Evaluation Pipeline

Direction #2 (Upgraded Gate-Native SatRAR-AIG C++ Engine):
  - 1024-bit Expressive + Distance-1 + CEX-Guided CircuitSim (TCAD'22)
  - Bounded 32-probe 2-literal SrarGate (`--max-pair-probes 32`)
  - Disjoint-Cone Multi-Move Sparse Batch Commit (`--max-batch-commit 8`, DAC'24)

Direction #3 (Deep Local-Optima Escape Engines):
  - #3A: Windowed Boolean E-Graph / Equality Saturation distributive kick (`egraph_kick`, E-morphic/BoolE)
  - #3B: Partitioned 8-Thread Randomized Multi-Add Transduction (`&rrr -X 1/-X 2 -Y 1/-Y 2 -J 8`,
         Miyasaka ASP-DAC 2024/2025) alternating distance (-Z 0) & level (-Z 1) partitioning,
         with exact sequential latch restoration & official UC Berkeley ABC `&cec` certification
  - Combined with top Stage 8H fast kicks (`mt_win_exact`, `mt_xag_npn`, `if4_sop_fx`, `refactor_N15_z`)
    and Choice Network crossover (`if4_a`, `if4_mfs2`, `if4_fx`) + Best-Parent Guard.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path("/Users/ethan/Desktop/EdaLab")
sys.path.insert(0, str(ROOT / "satrar-circuit-v2/scripts"))
from abc_aig_extreme_sweep import aig_to_aag
from stage8g_evolve import aag_to_aig, parse_ps, run_abc, FAST_COLLAPSE, DEEP_POLISH

BIN = ROOT / "satrar-circuit-v2/build-macos/satrar_v2"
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
EGRAPH_KICK = Path(
    os.environ.get(
        "SATRAR_EGRAPH_KICK",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/egraph_kick",
    )
)
OUT_ROOT = ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214"
OUT_ROOT.mkdir(parents=True, exist_ok=True)

# Starting directly from Stage 8H certified all-time best records!
CASES = [
    {
        "name": "b17",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
        "orig_aig": 27567,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8h_mockturtle_ucb_20261214/b17/b17_stage8h_best.aag",
        "budget_s": 420,
        "srar_cap_s": 30,
        "rrr_cap_s": 50,
        "rrr_K": 2500,
        "rrr_L": 500,
        "final_reserve_s": 25,
    },
    {
        "name": "b18",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
        "orig_aig": 81710,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8h_mockturtle_ucb_20261214/b18/b18_stage8h_best.aag",
        "budget_s": 660,
        "srar_cap_s": 50,
        "rrr_cap_s": 85,
        "rrr_K": 3500,
        "rrr_L": 700,
        "final_reserve_s": 45,
    },
    {
        "name": "b19",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
        "orig_aig": 163520,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8h_mockturtle_ucb_20261214/b19/b19_stage8h_best.aag",
        "budget_s": 960,
        "srar_cap_s": 70,
        "rrr_cap_s": 110,
        "rrr_K": 4000,
        "rrr_L": 800,
        "final_reserve_s": 105,
    },
]

FAST_KICKS = [
    {"name": "egraph_dist",    "kind": "egraph", "mode": "egraph_kick"},
    {"name": "mt_win_exact",   "kind": "mt",     "mode": "win_exact"},
    {"name": "mt_xag_npn",     "kind": "mt",     "mode": "xag_npn"},
    {"name": "if4_sop_fx",     "kind": "abc",    "cmd": "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2"},
    {"name": "refactor_N15_z", "kind": "abc",    "cmd": "&put; refactor -N 15 -z; rewrite -z; balance; refactor -N 15 -z; dc2; &get; &fraig; &dc2"},
]


def restore_seq_latches(orig_seq_aag: Path, comb_aig: Path, out_seq_aag: Path, out_seq_aig: Path) -> dict[str, int]:
    """Re-attach exact sequential latch (Q, D, init) header + symbols after combinational `&rrr`."""
    comb_aag = comb_aig.with_suffix(".comb.aag")
    aig_to_aag(comb_aig, comb_aag)
    orig_lines = [l for l in orig_seq_aag.read_text(encoding="ascii").splitlines() if l.strip()]
    hdr_o = orig_lines[0].split()
    assert hdr_o[0] == "aag"
    _, Mo, Io, Lo, Oo, Ao = hdr_o[0], int(hdr_o[1]), int(hdr_o[2]), int(hdr_o[3]), int(hdr_o[4]), int(hdr_o[5])
    orig_latches = [orig_lines[1 + Io + i].split() for i in range(Lo)]
    trailing = orig_lines[1 + Io + Lo + Oo + Ao :]

    c_lines = [l for l in comb_aag.read_text(encoding="ascii").splitlines() if l.strip()]
    hdr_c = c_lines[0].split()
    assert hdr_c[0] == "aag"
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


def run_satrar_dir2(in_aag: Path, out_aag: Path, seed: int, limit_s: int) -> dict:
    """Direction #2 SatRAR-AIG: 1024-bit CEX-Guided Sim + 32 pair-probes + Disjoint-Cone Batch Commit (8)."""
    env = os.environ.copy()
    env["SATRAR_ABC_EXE"] = str(ABC)
    out_aag.unlink(missing_ok=True)
    cmd = [
        str(BIN), "rar_optimize",
        "--input", str(in_aag),
        "--output", str(out_aag),
        "--policy", "greedy",
        "--threads", "8",
        "--batch1", "64",
        "--seed", str(seed),
        "--rank-alternatives",
        "--adaptive-batch",
        "--max-pair-probes", "32",
        "--max-batch-commit", "8",
        "--cec-shortlist", "4",
        "--checkpoint-every", "50",
        "--checkpoint-interval-seconds", "40",
        "--checkpoint-only-cec",
        "--multi-pass",
        "--compact-logs",
        "--limit-seconds", str(max(10, limit_s)),
    ]
    t0 = time.monotonic()
    p = subprocess.run(cmd, env=env, capture_output=True, text=True)
    dt = time.monotonic() - t0
    log = p.stdout + "\n" + p.stderr
    opt_line = timing_line = hist_line = ""
    for line in log.splitlines():
        s = line.strip()
        if s.startswith("rar_optimize "):
            opt_line = s
        elif s.startswith("timing_breakdown "):
            timing_line = s
        elif s.startswith("gain_histogram "):
            hist_line = s
    return {
        "srar_s": round(dt, 2),
        "opt_line": opt_line,
        "timing_line": timing_line,
        "hist_line": hist_line,
        "log": log,
    }


def run_fast_kick(base_aig: Path, base_aag: Path, base_and: int, arm: dict, kdir: Path, timeout_s: int = 60) -> dict:
    kdir.mkdir(parents=True, exist_ok=True)
    kname = arm["name"]
    kick_aig = kdir / "01_kick.aig"
    kick_aag = kdir / "01_kick.aag"
    if arm["kind"] in ("mt", "egraph"):
        exe = MOCKTURTLE_KICK if arm["kind"] == "mt" else EGRAPH_KICK
        t0 = time.monotonic()
        try:
            p = subprocess.run(
                [str(exe), "--mode", arm["mode"], "--input", str(base_aag), "--output", str(kick_aag)],
                capture_output=True, text=True, timeout=timeout_s,
            )
            dt = time.monotonic() - t0
            (kdir / "01_tool.log").write_text(p.stdout + "\n" + p.stderr, encoding="utf-8")
            if p.returncode != 0 or not kick_aag.is_file():
                return {"name": kname, "ok": False, "kick_s": round(dt, 2)}
            hdr = aag_to_aig(kick_aag, kick_aig)
            kick_and = hdr["A"]
        except subprocess.TimeoutExpired:
            return {"name": kname, "ok": False, "kick_s": round(time.monotonic() - t0, 2)}

        col_aig = kdir / "01b_col.aig"
        col_cmd = FAST_COLLAPSE if kick_and > base_and else "&dc2"
        _, cout, cdt = run_abc(
            f"&read {kick_aig}; &ps; {col_cmd}; &ps; &write {col_aig}; &cec {base_aig} {col_aig}; quit",
            timeout=120,
        )
        (kdir / "01b_col.log").write_text(cout, encoding="utf-8")
        cps = parse_ps(cout)
        if "Networks are equivalent." not in cout or not col_aig.is_file() or not cps:
            return {"name": kname, "ok": False, "kick_s": round(dt, 2)}
        col_and, col_lev = cps[-1]
        col_aag = kdir / "01b_col.aag"
        aig_to_aag(col_aig, col_aag)
        return {
            "name": kname, "ok": True,
            "kick_and": kick_and, "kick_s": round(dt, 2),
            "col_aig": col_aig, "col_aag": col_aag,
            "col_and": col_and, "col_lev": col_lev, "col_s": round(cdt, 2),
        }

    # ABC kick
    _, out, dt = run_abc(
        f"&read {base_aig}; &ps; {arm['cmd']}; &ps; &write {kick_aig}; &cec {base_aig} {kick_aig}; quit",
        timeout=timeout_s,
    )
    (kdir / "01_kick.log").write_text(out, encoding="utf-8")
    ps = parse_ps(out)
    if "Networks are equivalent." not in out or not kick_aig.is_file() or len(ps) < 2:
        return {"name": kname, "ok": False, "kick_s": round(dt, 2)}
    kick_and, kick_lev = ps[-1]
    col_aig, col_and, col_lev, col_s = kick_aig, kick_and, kick_lev, 0.0
    if kick_and > base_and:
        tmp = kdir / "01b_col.aig"
        _, cout, cdt = run_abc(
            f"&read {kick_aig}; &ps; {FAST_COLLAPSE}; &ps; &write {tmp}; &cec {base_aig} {tmp}; quit",
            timeout=120,
        )
        (kdir / "01b_col.log").write_text(cout, encoding="utf-8")
        col_s = cdt
        cps = parse_ps(cout)
        if "Networks are equivalent." in cout and tmp.is_file() and cps and cps[-1][0] < kick_and:
            col_aig, col_and, col_lev = tmp, cps[-1][0], cps[-1][1]
    aig_to_aag(col_aig, kick_aag)
    return {
        "name": kname, "ok": True,
        "kick_and": kick_and, "kick_s": round(dt, 2),
        "col_aig": col_aig, "col_aag": kick_aag,
        "col_and": col_and, "col_lev": col_lev, "col_s": round(col_s, 2),
    }


def run_rrr_transduction(
    base_aig: Path, base_aag: Path, rdir: Path, variant: str, seed: int, z_part: int,
    cap_s: int, K: int, L: int
) -> dict:
    """Direction #3B: Partitioned 8-Thread Multi-Add Randomized Transduction (`&rrr`, ASP-DAC 2024/2025)."""
    rdir.mkdir(parents=True, exist_ok=True)
    comb_aig = rdir / "01_rrr_comb.aig"
    seq_aag = rdir / "01_rrr_seq.aag"
    seq_aig = rdir / "01_rrr_seq.aig"
    if variant == "multi_X1":
        rcmd = f"&rrr -X 1 -Y 0 -Z {z_part} -J 8 -N 8 -K {K} -L {L} -B 8 -R {seed} -T {cap_s} -C 500 -e"
    elif variant == "deepsyn_Y2":
        rcmd = f"&rrr -X 2 -Y 2 -Z {z_part} -J 8 -N 8 -K {K} -L {L} -B 8 -R {seed} -T {cap_s} -C 300 -e"
    else:
        rcmd = f"&rrr -X 2 -Y 1 -Z {z_part} -J 8 -N 8 -K {K} -L {L} -B 8 -R {seed} -T {cap_s} -C 300 -e"

    _, out, dt = run_abc(
        f"&read {base_aig}; &ps; {rcmd}; &ps; {DEEP_POLISH}; &ps; &write {comb_aig}; quit",
        timeout=cap_s + 120,
    )
    (rdir / "01_rrr.log").write_text(out, encoding="utf-8")
    if not comb_aig.is_file():
        return {"ok": False, "variant": variant, "rrr_s": round(dt, 2)}
    try:
        hdr = restore_seq_latches(base_aag, comb_aig, seq_aag, seq_aig)
    except Exception as e:
        (rdir / "01_restore_err.log").write_text(str(e), encoding="utf-8")
        return {"ok": False, "variant": variant, "rrr_s": round(dt, 2)}
    _, cout, cec_s = run_abc(f"&cec {base_aig} {seq_aig}; &read {seq_aig}; &ps; quit", timeout=120)
    (rdir / "01_cec.log").write_text(cout, encoding="utf-8")
    ok = "Networks are equivalent." in cout
    ps = parse_ps(cout)
    r_and, r_lev = ps[-1] if ps else (hdr["A"], -1)
    comb_aig.unlink(missing_ok=True)
    return {
        "ok": ok, "variant": variant, "rrr_s": round(dt, 2), "cec_s": round(cec_s, 2),
        "aig": seq_aig, "aag": seq_aag, "and": r_and, "lev": r_lev,
    }


def run_circuit(c: dict, all_summaries: list[dict]) -> dict:
    name = c["name"]
    cdir = OUT_ROOT / name
    cdir.mkdir(parents=True, exist_ok=True)

    orig_aig = cdir / "orig_golden.aig"
    run_abc(f"read_bench {c['orig_bench']}; strash; &get; &write {orig_aig}; quit", timeout=180)
    assert orig_aig.is_file()

    best_aag = cdir / f"{name}_stage8i_best.aag"
    best_aig = cdir / f"{name}_stage8i_best.aig"
    shutil.copy2(c["input_aag"], best_aag)
    start_hdr = aag_to_aig(best_aag, best_aig)
    start_and = start_hdr["A"]
    best_and = start_and
    best_lev = -1

    archive: list[tuple[str, str, Path, int]] = [("base", f"start_{start_and}", best_aig, start_and)]
    t_start = time.monotonic()
    deadline = t_start + c["budget_s"]
    gen = 0
    gen_logs = []
    rrr_variants = ["multi_X1", "deepsyn_Y2", "transtoch_Y1"]

    print(
        f"\n================ [{name}] Stage 8I (Dir#2 CEX-Sim+Batch + Dir#3 E-Graph+&rrr) START "
        f"budget={c['budget_s']}s start={start_and} (orig={c['orig_aig']}) ================",
        flush=True,
    )

    while True:
        rem = deadline - time.monotonic()
        if rem <= c["final_reserve_s"] + 45:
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

        # --- Step 1: Direction #3B Primary Escape — 8-Thread Partitioned Multi-Add Randomized Transduction (`&rrr`) ---
        # Runs FIRST in each generation with alternating partition mode (-Z 0 distance vs -Z 1 level) & variant!
        rrr_var = rrr_variants[(gen - 1) % len(rrr_variants)]
        z_part = (gen - 1) % 2
        r_cap = int(min(c["rrr_cap_s"], max(25, rem - c["final_reserve_s"] - 65)))
        rrr_dir = gdir / f"rrr_{rrr_var}_Z{z_part}"
        rres = run_rrr_transduction(
            gen_base_aig, gen_base_aag, rrr_dir, rrr_var, seed=gen * 37 + 11, z_part=z_part,
            cap_s=r_cap, K=c["rrr_K"], L=c["rrr_L"],
        )
        gen_pool: list[tuple[str, str, Path, int]] = [("base", f"g{gen}_base", gen_base_aig, gen_start_and)]
        if rres["ok"]:
            r_and = rres["and"]
            if r_and < best_and:
                best_and, best_lev = r_and, rres["lev"]
                shutil.copy2(rres["aag"], best_aag)
                shutil.copy2(rres["aig"], best_aig)
            # Harvest with Direction #2 SatRAR (1024-bit CEX-Sim + 32 pair-probes + Disjoint-Cone Batch Commit)
            rem2 = deadline - time.monotonic()
            srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 30)))
            r_srar_aag = rrr_dir / "02_srar.aag"
            r_srar_aig = rrr_dir / "02_srar.aig"
            r_pol_aig = rrr_dir / "03_pol.aig"
            r_pol_aag = rrr_dir / "03_pol.aag"
            sres = run_satrar_dir2(rres["aag"], r_srar_aag, seed=gen * 100 + 3, limit_s=srar_lim)
            (rrr_dir / "02_srar.log").write_text(sres["log"], encoding="utf-8")
            shdr = aag_to_aig(r_srar_aag if r_srar_aag.is_file() else rres["aag"], r_srar_aig)
            _, pout, pol_s = run_abc(
                f"&read {r_srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {r_pol_aig}; &cec {gen_base_aig} {r_pol_aig}; quit",
                timeout=180,
            )
            (rrr_dir / "03_pol.log").write_text(pout, encoding="utf-8")
            pps = parse_ps(pout)
            pol_and, pol_lev = pps[-1] if pps else (shdr["A"], -1)
            pol_cec = "Networks are equivalent." in pout
            if pol_cec and r_pol_aig.is_file():
                aig_to_aag(r_pol_aig, r_pol_aag)
                gen_pool.append((f"rrr_{rrr_var}", f"g{gen}_rrr", r_pol_aig, pol_and))
                if pol_and < best_and:
                    best_and, best_lev = pol_and, pol_lev
                    shutil.copy2(r_pol_aag, best_aag)
                    shutil.copy2(r_pol_aig, best_aig)
            gen_events.append({
                "step": f"rrr_{rrr_var}_Z{z_part}", "rrr_and": r_and, "rrr_s": rres["rrr_s"],
                "srar_and": shdr["A"], "srar_delta": r_and - shdr["A"], "srar_s": sres["srar_s"],
                "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                "cec_ok": pol_cec, "best_and": best_and, "hist_line": sres["hist_line"],
            })
            print(
                f"  [{name} g{gen:02d} RRR-{rrr_var:11s} Z{z_part}] rrr={r_and}({rres['rrr_s']:4.1f}s) "
                f"-> srar2={shdr['A']}(-{r_and-shdr['A']}, {sres['srar_s']:4.1f}s) "
                f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} | cec={pol_cec}",
                flush=True,
            )
        else:
            print(f"  [{name} g{gen:02d} RRR-{rrr_var:11s} Z{z_part}] FAIL ({rres['rrr_s']}s)", flush=True)

        # --- Step 2: Parallel Fast Orthogonal Kicks (Dir#3A E-Graph + mockturtle + ABC) from NEW best! ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 45:
            k_base_aig = gdir / "k_base.aig"
            k_base_aag = gdir / "k_base.aag"
            shutil.copy2(best_aig, k_base_aig)
            shutil.copy2(best_aag, k_base_aag)
            k_base_and = best_and

            t_k = time.monotonic()
            k_results = []
            with concurrent.futures.ThreadPoolExecutor(max_workers=len(FAST_KICKS)) as ex:
                futs = [
                    ex.submit(run_fast_kick, k_base_aig, k_base_aag, k_base_and, arm, gdir / f"k_{arm['name']}", 60)
                    for arm in FAST_KICKS
                ]
                for fut in futs:
                    k_results.append(fut.result())
            print(
                f"  [{name} g{gen:02d} PAR-KICKS({time.monotonic()-t_k:.1f}s)] "
                + ", ".join(
                    f"{r['name']}={r['kick_and']}->{r['col_and']}({r['kick_s']}+{r['col_s']}s)"
                    if r["ok"] else f"{r['name']}=FAIL"
                    for r in k_results
                ),
                flush=True,
            )
            valid_k = sorted([r for r in k_results if r["ok"]], key=lambda x: x["col_and"])
            for r in valid_k:
                if r["col_and"] <= int(best_and * 1.015):
                    gen_pool.append((r["name"], f"g{gen}_{r['name']}_col", r["col_aig"], r["col_and"]))
                if r["col_and"] < best_and:
                    best_and, best_lev = r["col_and"], r["col_lev"]
                    shutil.copy2(r["col_aag"], best_aag)
                    shutil.copy2(r["col_aig"], best_aig)

            # Harvest Top-1 kick (usually mt_win_exact or egraph_dist!) with Direction #2 SatRAR!
            # Always also harvest egraph_dist once if it landed within +0.5% to measure its real synergy!
            to_harvest = valid_k[:1]
            eg_rec = next((r for r in valid_k[1:] if r["name"] == "egraph_dist" and r["col_and"] <= int(best_and * 1.005)), None)
            if eg_rec is not None:
                to_harvest.append(eg_rec)
            elif len(valid_k) >= 2 and valid_k[1]["col_and"] <= int(best_and * 1.005):
                to_harvest.append(valid_k[1])

            for ridx, kr in enumerate(to_harvest, 1):
                rem2 = deadline - time.monotonic()
                if rem2 <= c["final_reserve_s"] + 30:
                    break
                kdir = gdir / f"k_{kr['name']}"
                srar_aag = kdir / "02_srar.aag"
                srar_aig = kdir / "02_srar.aig"
                pol_aig = kdir / "03_pol.aig"
                pol_aag = kdir / "03_pol.aag"
                srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 25)))
                sres = run_satrar_dir2(kr["col_aag"], srar_aag, seed=gen * 100 + ridx * 23, limit_s=srar_lim)
                (kdir / "02_srar.log").write_text(sres["log"], encoding="utf-8")
                shdr = aag_to_aig(srar_aag if srar_aag.is_file() else kr["col_aag"], srar_aig)
                _, pout, pol_s = run_abc(
                    f"&read {srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {pol_aig}; &cec {k_base_aig} {pol_aig}; quit",
                    timeout=180,
                )
                (kdir / "03_pol.log").write_text(pout, encoding="utf-8")
                pps = parse_ps(pout)
                pol_and, pol_lev = pps[-1] if pps else (shdr["A"], -1)
                pol_cec = "Networks are equivalent." in pout
                if pol_cec and pol_aig.is_file():
                    aig_to_aag(pol_aig, pol_aag)
                    gen_pool.append((kr["name"], f"g{gen}_{kr['name']}_pol", pol_aig, pol_and))
                    if pol_and < best_and:
                        best_and, best_lev = pol_and, pol_lev
                        shutil.copy2(pol_aag, best_aag)
                        shutil.copy2(pol_aig, best_aig)
                gen_events.append({
                    "step": kr["name"], "kick_and": kr["kick_and"], "col_and": kr["col_and"],
                    "srar_and": shdr["A"], "srar_delta": kr["col_and"] - shdr["A"], "srar_s": sres["srar_s"],
                    "pol_and": pol_and, "pol_lev": pol_lev, "cec_ok": pol_cec, "best_and": best_and,
                    "hist_line": sres["hist_line"],
                })
                print(
                    f"  [{name} g{gen:02d} HARV{ridx} {kr['name']:12s}] col={kr['col_and']} -> srar2={shdr['A']}(-{kr['col_and']-shdr['A']}, {sres['srar_s']:4.1f}s) "
                    f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} | cec={pol_cec}",
                    flush=True,
                )

        # --- Step 3: Choice Network Crossover (combining &rrr + egraph_dist + mt_win_exact + mt_xag + ABC parents!) ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 30:
            cand_pool = list(gen_pool) + [a for a in archive if a[2].is_file()]
            cand_pool = [x for x in cand_pool if x[2].is_file() and x[3] <= int(best_and * 1.012)]
            cand_pool.sort(key=lambda x: x[3])
            chosen_parents = [("best", f"g{gen}_curbest", best_aig, best_and)]
            seen_paths = {str(best_aig)}
            seen_fams: set[str] = set()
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
                best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = 10**9, -1, None, ""
                ch_total_s = 0.0
                for ename, ecmd in [
                    ("if4_a",    f"fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                    ("if4_mfs2", f"fraig_restore; if -K 4 -a; mfs2 -W 4 -M 500 -e -d; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                ]:
                    eaig = csub / f"01_ch_{ename}.aig"
                    _, cout, edt = run_abc(
                        f"{store_cmds}; {ecmd}; &ps; &write {eaig}; &cec {gen_base_aig} {eaig}; quit",
                        timeout=180,
                    )
                    (csub / f"01_ch_{ename}.log").write_text(cout, encoding="utf-8")
                    ch_total_s += edt
                    cps = parse_ps(cout)
                    if "Networks are equivalent." in cout and eaig.is_file() and cps and cps[-1][0] < best_ch_and:
                        best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = cps[-1][0], cps[-1][1], eaig, ename

                if best_ch_aig is not None and best_ch_and <= best_parent_and:
                    ch_aag = csub / "01_ch.aag"
                    ch_srar_aag = csub / "02_srar.aag"
                    ch_srar_aig = csub / "02_srar.aig"
                    ch_pol_aig = csub / "03_pol.aig"
                    ch_pol_aag = csub / "03_pol.aag"
                    aig_to_aag(best_ch_aig, ch_aag)
                    rem2 = deadline - time.monotonic()
                    srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 15)))
                    sres = run_satrar_dir2(ch_aag, ch_srar_aag, seed=gen * 100 + 77, limit_s=srar_lim)
                    (csub / "02_srar.log").write_text(sres["log"], encoding="utf-8")
                    shdr = aag_to_aig(ch_srar_aag if ch_srar_aag.is_file() else ch_aag, ch_srar_aig)
                    _, pout, pol_s = run_abc(
                        f"&read {ch_srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {ch_pol_aig}; &cec {gen_base_aig} {ch_pol_aig}; quit",
                        timeout=180,
                    )
                    (csub / "03_pol.log").write_text(pout, encoding="utf-8")
                    pps = parse_ps(pout)
                    pol_and, pol_lev = pps[-1] if pps else (shdr["A"], -1)
                    pol_cec = "Networks are equivalent." in pout
                    if pol_cec and ch_pol_aig.is_file():
                        aig_to_aag(ch_pol_aig, ch_pol_aag)
                        archive.append(("choice", f"g{gen}_choice", ch_pol_aig, pol_and))
                        if pol_and < best_and:
                            best_and, best_lev = pol_and, pol_lev
                            shutil.copy2(ch_pol_aag, best_aag)
                            shutil.copy2(ch_pol_aig, best_aig)
                    gen_events.append({
                        "step": f"choice_{best_ch_tag}", "parents": len(chosen_parents),
                        "choice_and": best_ch_and, "srar_and": shdr["A"], "pol_and": pol_and,
                        "cec_ok": pol_cec, "best_and": best_and, "hist_line": sres["hist_line"],
                    })
                    print(
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}p,{best_ch_tag:8s})] ch={best_ch_and}({ch_total_s:4.1f}s) "
                        f"-> srar2={shdr['A']}(-{best_ch_and-shdr['A']}, {sres['srar_s']:4.1f}s) "
                        f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} | cec={pol_cec}",
                        flush=True,
                    )
                else:
                    print(
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}p) GUARD] skipped "
                        f"(choice={best_ch_and} > best_parent={best_parent_and}, {ch_total_s:.1f}s)",
                        flush=True,
                    )

        for fam, tag, pp, pa in gen_pool:
            if pp.is_file() and pp != gen_base_aig:
                archive.append((fam, tag, pp, pa))
        dedup = {}
        for fam, tag, ap, aa in sorted(archive, key=lambda x: x[3]):
            if str(ap) not in dedup:
                dedup[str(ap)] = (fam, tag, ap, aa)
        archive = list(dedup.values())[:6]

        elapsed_now = time.monotonic() - t_start
        gen_logs.append({
            "gen": gen, "elapsed_s": round(elapsed_now, 2),
            "gen_start_and": gen_start_and, "gen_end_best_and": best_and,
            "gen_delta": gen_start_and - best_and, "events": gen_events,
        })
        print(
            f"--- [{name} g{gen:02d} SUMMARY] t={elapsed_now:.1f}s | {gen_start_and} -> {best_and} "
            f"(gen_delta=-{gen_start_and-best_and}, total={best_and-start_and:+d}) ---",
            flush=True,
        )

        cur_rec = {
            "circuit": name, "orig_aig": c["orig_aig"], "start_and": start_and,
            "best_and": best_and, "best_lev": best_lev, "best_aag": str(best_aag),
            "elapsed_s": round(elapsed_now, 2), "generations": gen_logs,
        }
        tmp_all = [x for x in all_summaries if x["circuit"] != name] + [cur_rec]
        (OUT_ROOT / "summary.json").write_text(json.dumps(tmp_all, indent=2), encoding="utf-8")

    # Final independent end-to-end official ABC &cec against original ITC99 .bench golden!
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
        "circuit": name, "orig_aig": c["orig_aig"], "start_and": start_and,
        "best_and": best_and, "best_lev": best_lev, "best_latches": fin_hdr["L"],
        "best_aag": str(best_aag), "budget_s": c["budget_s"], "elapsed_s": round(total_wall, 2),
        "final_cec_s": round(fcec_s, 2), "delta_vs_start": best_and - start_and,
        "reduction_vs_orig_pct": round(100.0 * (c["orig_aig"] - best_and) / c["orig_aig"], 2),
        "final_cec_ok": final_cec_ok, "generations": gen_logs,
    }
    print(
        f"================ [{name}] Stage 8I DONE in {total_wall:.1f}s | {start_and} -> {best_and} "
        f"(lev={best_lev}, delta={best_and-start_and:+d}, vs orig -{rec['reduction_vs_orig_pct']:.2f}%) "
        f"| FINAL GOLDEN CEC={final_cec_ok} ({fcec_s:.1f}s) ================\n",
        flush=True,
    )
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--circuits", nargs="*", default=["b17", "b18", "b19"])
    args = ap.parse_args()
    assert BIN.is_file() and ABC.is_file() and MOCKTURTLE_KICK.is_file() and EGRAPH_KICK.is_file()
    selected = [c for c in CASES if c["name"] in set(args.circuits)]
    all_summaries: list[dict] = []
    for c in selected:
        rec = run_circuit(c, all_summaries)
        all_summaries.append(rec)
        (OUT_ROOT / "summary.json").write_text(json.dumps(all_summaries, indent=2), encoding="utf-8")
    print("ALL STAGE 8I (DIR#2 + DIR#3) RUNS COMPLETED!", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
