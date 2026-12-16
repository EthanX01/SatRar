#!/usr/bin/env python3
"""Minimal Controlled Experiment 2: Stage 9X v2 `Full` vs `w/o SatRAR` (Same Wall-Clock Budget).

Measures:
  1. Final Golden-&cec-verified 2-input AIG AND delta (mean ± std across seeds, paired wins)
  2. Time-to-Target (TTT) to fixed AND milestones (19,000 / 18,600 / 18,300) + Anytime curve
  3. Exact Step-by-Step Verification Cost Breakdown (opt_s vs &cec_s & call counts per phase)

Strictly sequential execution on the same host for fair timing comparison.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "satrar-circuit-v2/scripts"))
from abc_aig_extreme_sweep import aig_to_aag
from stage9_evolve import (
    aag_to_aig,
    file_sha256,
    parse_ps,
    resolve_tool,
    run_abc,
    run_satrar,
)

SUPER = (
    "&fraig -C 2000; &dc2; &dc3; &put; resub -K 12 -N 3 -F 2; &get; &dc2; "
    "&resub -K 16 -N 3 -l; &dc2; &dch -f; &dc2; &resub -K 16 -N 3 -l; &dc2"
)

CHOICE_VIEWS = [
    ("K2_A4", f"fraig_restore; if -K 2 -a -A 4; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K3_A4", f"fraig_restore; if -K 3 -a -A 4; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K4_F3", f"fraig_restore; if -K 4 -a -F 3; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K4_A4", f"fraig_restore; if -K 4 -a -A 4; strash; fraig -C 2000; dc2; &get; {SUPER}"),
]

EXT_DONORS = [
    ("mt_win_exact", "mt",     "win_exact"),
    ("mt_xag_npn",   "mt",     "xag_npn"),
    ("egraph_dist",  "egraph", "egraph_kick"),
]


def read_aig_header(aig_path: Path) -> tuple[int, int, int, int, int]:
    with aig_path.open("rb") as f:
        hdr = f.readline(256).decode("ascii").split()
    assert hdr[0] == "aig"
    return tuple(map(int, hdr[1:6]))


def run_one_arm(
    arm_name: str,
    satrar_policy: str,  # "always" | "adaptive" | "off"
    start_aag: Path,
    gold_aig: Path,
    out_dir: Path,
    budget_s: int,
    seed: int,
    targets: list[int],
    abc_bin: Path,
    satrar_bin: Path,
    win_bin: Path | None,
    mt_bin: Path | None,
    eg_bin: Path | None,
) -> dict:
    enable_satrar = satrar_policy != "off"
    out_dir.mkdir(parents=True, exist_ok=True)
    snap_dir = out_dir / "snapshots"
    snap_dir.mkdir(exist_ok=True)
    best_aag = out_dir / f"{arm_name}_best.aag"
    best_aig = out_dir / f"{arm_name}_best.aig"
    shutil.copy2(start_aag, best_aag)
    aag_to_aig(best_aag, best_aig)

    _, init_out, init_cec_dt = run_abc(abc_bin, f"&cec {gold_aig} {best_aig}; &read {best_aig}; &ps; quit", timeout=120)
    assert "Networks are equivalent." in init_out, f"start failed &cec for {arm_name}"
    start_and, start_lev = parse_ps(init_out)[-1]
    best_and, best_lev = start_and, start_lev

    t0 = time.monotonic()
    deadline = t0 + budget_s
    lock = threading.Lock()

    # Separate wall-clock phase timings + CPU-summed opt/cec verification counters
    vcost = {
        "donor_opt_cpu_s": 0.0, "donor_cec_cpu_s": 0.0, "donor_cec_calls": 0,
        "donor_wall_s": 0.0,
        "win_local_opt_cpu_s": 0.0, "win_local_cec_cpu_s": 0.0, "win_local_cec_calls": 0,
        "win_global_opt_cpu_s": 0.0, "win_global_cec_cpu_s": 0.0, "win_global_cec_calls": 0,
        "win_wall_s": 0.0,
        "choice_opt_cpu_s": 0.0, "choice_cec_cpu_s": 0.0, "choice_cec_calls": 0,
        "choice_wall_s": 0.0,
        "satrar_opt_wall_s": 0.0, "satrar_pol_opt_s": 0.0, "satrar_pol_cec_s": 0.0, "satrar_cec_calls": 0,
        "satrar_wall_s": 0.0,
        "final_golden_cec_s": 0.0,
    }

    timeline = [{"elapsed_s": 0.0, "best_and": start_and, "best_lev": start_lev, "phase": "init", "tag": "start"}]
    ttt: dict[str, float | None] = {str(th): (0.0 if start_and <= th else None) for th in targets}

    bank: dict[str, dict] = {}
    order_ctr = 0

    def add_bank(src_aig: Path, and_c: int, lev: int, tag: str, is_escape: bool = False) -> str:
        nonlocal order_ctr
        sha = file_sha256(src_aig)
        if sha not in bank:
            order_ctr += 1
            sp = snap_dir / f"{order_ctr:04d}_{sha[:12]}_{tag}.aig"
            shutil.copy2(src_aig, sp)
            bank[sha] = {
                "sha": sha, "and": and_c, "lev": lev,
                "path": sp, "tag": tag, "is_escape": is_escape, "order": order_ctr,
            }
        return sha

    def maybe_update(cand_aig: Path, cand_and: int, cand_lev: int, phase: str, tag: str, is_escape: bool = False) -> int:
        nonlocal best_and, best_lev
        cap = 1.025 if is_escape else 1.012
        if cand_and <= int(best_and * cap):
            add_bank(cand_aig, cand_and, cand_lev, tag, is_escape=is_escape)
        if cand_and < best_and or (cand_and == best_and and 0 < cand_lev < best_lev):
            delta = best_and - cand_and
            best_and, best_lev = cand_and, cand_lev
            shutil.copy2(cand_aig, best_aig)
            aig_to_aag(best_aig, best_aag)
            el = round(time.monotonic() - t0, 2)
            timeline.append({"elapsed_s": el, "best_and": best_and, "best_lev": best_lev, "phase": phase, "tag": tag})
            for th in targets:
                k = str(th)
                if ttt[k] is None and best_and <= th:
                    ttt[k] = el
            return delta
        return 0

    add_bank(best_aig, best_and, best_lev, "init", is_escape=False)
    print(f"=== [{arm_name}] seed={seed} satrar_policy={satrar_policy} start={start_and}@{start_lev} budget={budget_s}s ===", flush=True)

    wave = 0
    stall_waves = 0
    srar_invocations = 0
    srar_direct_saved = 0
    latest_hotspots: Path | None = None

    while time.monotonic() < deadline - 20:
        wave += 1
        wdir = out_dir / f"wave{wave:02d}"
        wdir.mkdir(exist_ok=True)
        w_base_aig = wdir / "base.aig"
        w_base_aag = wdir / "base.aag"
        shutil.copy2(best_aig, w_base_aig)
        shutil.copy2(best_aag, w_base_aag)
        w_start_and = best_and

        tight_pool = [e for e in bank.values() if e["and"] <= int(best_and * 1.025)]
        shallow_elite = min((e for e in tight_pool if e["lev"] > 0), key=lambda e: (e["lev"], e["and"]), default=None)
        hop_src = shallow_elite["path"] if (wave % 2 == 0 and shallow_elite and shallow_elite["lev"] < best_lev) else w_base_aig

        # ---- Phase 1: Donors (split opt vs &cec timing!) ----
        t_p1 = time.monotonic()
        s1 = (seed * 17 + wave * 13) % 97 + 1
        s2 = (seed * 29 + wave * 23) % 97 + 1
        s3 = (seed * 41 + wave * 31) % 97 + 1
        s4 = (seed * 53 + wave * 37) % 97 + 1
        ds_t = 18

        abc_jobs = [
            ("resub16_z",  w_base_aig, False, f"&put; balance; rewrite -z; refactor -N 15 -z; resub -K 16 -N 3; dc2; &get; {SUPER}"),
            ("ref15_z",    w_base_aig, False, f"&put; refactor -N 15 -l; rewrite -z; refactor -N 15 -z; dc2; &get; {SUPER}"),
            ("odc_g_ds",   w_base_aig, True,  f"&put; if -K 6 -g; strash; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s1}; {SUPER}"),
            ("odc_a_ds",   w_base_aig, True,  f"&put; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s2}; {SUPER}"),
            ("fx6_ds",     w_base_aig, True,  f"&put; if -K 6 -a; sop; fx; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s3}; {SUPER}"),
            ("hop_ds",     hop_src,    True,  f"&deepsyn -T {ds_t + 6} -I 1 -J 120 -t -S {(s1 + s4) % 97 + 1}; {SUPER}"),
        ]

        def _run_abc_donor(item):
            dname, src_p, is_esc, dcmd = item
            oaig = wdir / f"d_{dname}.aig"
            t_cap = max(25, min(70, int(deadline - time.monotonic() - 12)))
            _, opt_out, opt_dt = run_abc(abc_bin, f"&read {src_p}; {dcmd}; &ps; &write {oaig}; quit", timeout=t_cap)
            ps = parse_ps(opt_out)
            if not oaig.is_file() or not ps:
                with lock:
                    vcost["donor_opt_cpu_s"] += opt_dt
                return dname, None, False, 10**9, -1, is_esc
            _, cec_out, cec_dt = run_abc(abc_bin, f"&cec {w_base_aig} {oaig}; quit", timeout=40)
            with lock:
                vcost["donor_opt_cpu_s"] += opt_dt
                vcost["donor_cec_cpu_s"] += cec_dt
                vcost["donor_cec_calls"] += 1
            ok = "Networks are equivalent." in cec_out
            return dname, oaig, ok, ps[-1][0], ps[-1][1], is_esc

        def _run_ext_donor(item):
            dname, kind, mode = item
            exe = mt_bin if kind == "mt" else eg_bin
            if exe is None:
                return dname, None, False, 10**9, -1, True
            oaag = wdir / f"d_{dname}.aag"
            oaig = wdir / f"d_{dname}.aig"
            t1 = time.monotonic()
            try:
                p = subprocess.run([str(exe), "--mode", mode, "--input", str(w_base_aag), "--output", str(oaag)],
                                   capture_output=True, text=True, timeout=40)
                if p.returncode != 0 or not oaag.is_file():
                    with lock:
                        vcost["donor_opt_cpu_s"] += time.monotonic() - t1
                    return dname, None, False, 10**9, -1, True
                aag_to_aig(oaag, oaig)
                _, opt_out, _ = run_abc(abc_bin, f"&read {oaig}; {SUPER}; &ps; &write {oaig}; quit", timeout=45)
                opt_dt = time.monotonic() - t1
                ps = parse_ps(opt_out)
                if not ps:
                    with lock:
                        vcost["donor_opt_cpu_s"] += opt_dt
                    return dname, None, False, 10**9, -1, True
                _, cec_out, cec_dt = run_abc(abc_bin, f"&cec {w_base_aig} {oaig}; quit", timeout=40)
                with lock:
                    vcost["donor_opt_cpu_s"] += opt_dt
                    vcost["donor_cec_cpu_s"] += cec_dt
                    vcost["donor_cec_calls"] += 1
                ok = "Networks are equivalent." in cec_out
                return dname, oaig, ok, ps[-1][0], ps[-1][1], True
            except Exception:
                return dname, None, False, 10**9, -1, True

        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
            futs = [ex.submit(_run_abc_donor, it) for it in abc_jobs] + [ex.submit(_run_ext_donor, it) for it in EXT_DONORS]
            for fut in concurrent.futures.as_completed(futs):
                dname, oaig, ok, dand, dlev, is_esc = fut.result()
                if ok and oaig is not None:
                    maybe_update(oaig, dand, dlev, "donors", f"w{wave}_{dname}", is_escape=is_esc)
        vcost["donor_wall_s"] += time.monotonic() - t_p1

        # ---- Phase 2: Window LNS (every 2nd wave; SAT-guided if hotspots exist, else Topo) ----
        if win_bin is not None and wave % 2 == 0 and time.monotonic() < deadline - 45:
            t_p2 = time.monotonic()
            ldir = wdir / "win_lns"
            ldir.mkdir(exist_ok=True)
            use_sat = bool(enable_satrar and latest_hotspots and latest_hotspots.is_file() and latest_hotspots.stat().st_size > 100)
            wmode = "sat-guided" if use_sat else "topo"
            wshift = 0.5 if (not use_sat and wave % 4 == 0) else 0.0
            ecmd = [str(win_bin), "extract", "--input", str(best_aag), "--out-dir", str(ldir),
                    "--mode", wmode, "--window-size", "4500", "--max-windows", "4", "--shift", str(wshift)]
            if use_sat:
                ecmd += ["--scores", str(latest_hotspots)]
            ep = subprocess.run(ecmd, capture_output=True, text=True, timeout=45)
            if ep.returncode == 0 and ep.stdout.strip():
                wins = json.loads(ep.stdout).get("windows", [])

                def _opt_w(w):
                    wid = int(w["index"])
                    waag = Path(w["aag"])
                    wman = str(w["manifest"])
                    orig_n = int(w["num_ands"])
                    win_in = ldir / f"w{wid:02d}_in.aig"
                    win_opt = ldir / f"w{wid:02d}_opt.aig"
                    win_aag = ldir / f"w{wid:02d}_opt.aag"
                    aag_to_aig(waag, win_in)
                    ws = (seed * 19 + wave * 37 + wid * 13) % 97 + 1
                    _, oo, odt = run_abc(abc_bin, f"&read {win_in}; &deepsyn -T 10 -I 1 -J 90 -t -S {ws}; {SUPER}; &ps; &write {win_opt}; quit", timeout=35)
                    ps = parse_ps(oo)
                    if not win_opt.is_file() or not ps or ps[-1][0] >= orig_n:
                        with lock:
                            vcost["win_local_opt_cpu_s"] += odt
                        return None
                    _, co, cdt = run_abc(abc_bin, f"&cec {win_in} {win_opt}; quit", timeout=25)
                    with lock:
                        vcost["win_local_opt_cpu_s"] += odt
                        vcost["win_local_cec_cpu_s"] += cdt
                        vcost["win_local_cec_calls"] += 1
                    if "Networks are equivalent." in co:
                        aig_to_aag(win_opt, win_aag)
                        return wid, win_aag, orig_n - ps[-1][0], wman
                    return None

                imp = []
                with concurrent.futures.ThreadPoolExecutor(max_workers=min(4, len(wins))) as ex:
                    for r in ex.map(_opt_w, wins):
                        if r is not None:
                            imp.append(r)
                imp.sort(key=lambda x: -x[2])
                for wid, oaag, loc_g, wman in imp[:2]:
                    if time.monotonic() >= deadline - 25:
                        break
                    st_aag = ldir / f"st_w{wid:02d}.aag"
                    st_aig = ldir / f"st_w{wid:02d}.aig"
                    pol_aig = ldir / f"st_w{wid:02d}_pol.aig"
                    sp = subprocess.run([str(win_bin), "stitch", "--global", str(best_aag), "--manifest", wman,
                                         "--opt-win", str(oaag), "--output", str(st_aag)],
                                        capture_output=True, text=True, timeout=30)
                    if sp.returncode != 0 or not st_aag.is_file():
                        continue
                    aag_to_aig(st_aag, st_aig)
                    _, po, pdt = run_abc(abc_bin, f"&read {st_aig}; {SUPER}; &ps; &write {pol_aig}; quit", timeout=50)
                    pps = parse_ps(po)
                    vcost["win_global_opt_cpu_s"] += pdt
                    if not pol_aig.is_file() or not pps:
                        continue
                    _, gco, gcdt = run_abc(abc_bin, f"&cec {w_base_aig} {pol_aig}; quit", timeout=45)
                    vcost["win_global_cec_cpu_s"] += gcdt
                    vcost["win_global_cec_calls"] += 1
                    if "Networks are equivalent." in gco:
                        maybe_update(pol_aig, pps[-1][0], pps[-1][1], "window", f"w{wave}_{wmode}_w{wid}", is_escape=True)
            vcost["win_wall_s"] += time.monotonic() - t_p2

        # ---- Phase 3: Tight <= +2.5% Multi-K Choice Fusion (split opt vs &cec!) ----
        if time.monotonic() < deadline - 20:
            t_p3 = time.monotonic()
            eligible = [e for e in bank.values() if e["and"] <= int(best_and * 1.025)]
            if len(eligible) < 4:
                eligible = sorted(bank.values(), key=lambda e: e["and"])[:10]
            chosen: list[Path] = []
            seen_p: set[str] = set()

            def _pick(entries, limit):
                cnt = 0
                for e in entries:
                    if len(chosen) >= 16 or cnt >= limit:
                        break
                    if e["sha"] not in seen_p:
                        chosen.append(e["path"])
                        seen_p.add(e["sha"])
                        cnt += 1

            _pick(sorted(eligible, key=lambda e: (e["and"], e["lev"])), 6)
            _pick(sorted([e for e in eligible if e["lev"] > 0], key=lambda e: (e["lev"], e["and"])), 3)
            _pick(sorted([e for e in eligible if e["lev"] > 0], key=lambda e: (-e["lev"], e["and"])), 3)
            _pick(sorted(eligible, key=lambda e: -e["order"]), 6)
            if file_sha256(best_aig) not in seen_p:
                chosen.append(best_aig)

            if len(chosen) >= 2:
                store_cmds = "; ".join(f"read_aiger {p}; fraig_store" for p in chosen)

                def _run_v(item):
                    vname, vcmd = item
                    vaig = wdir / f"choice_{vname}.aig"
                    t_cap = max(25, min(65, int(deadline - time.monotonic() - 10)))
                    _, vo, odt = run_abc(abc_bin, f"{store_cmds}; {vcmd}; &ps; &write {vaig}; quit", timeout=t_cap)
                    ps = parse_ps(vo)
                    if not vaig.is_file() or not ps:
                        with lock:
                            vcost["choice_opt_cpu_s"] += odt
                        return vname, None, False, 10**9, -1
                    _, co, cdt = run_abc(abc_bin, f"&cec {w_base_aig} {vaig}; quit", timeout=40)
                    with lock:
                        vcost["choice_opt_cpu_s"] += odt
                        vcost["choice_cec_cpu_s"] += cdt
                        vcost["choice_cec_calls"] += 1
                    ok = "Networks are equivalent." in co
                    return vname, vaig, ok, ps[-1][0], ps[-1][1]

                with concurrent.futures.ThreadPoolExecutor(max_workers=len(CHOICE_VIEWS)) as ex:
                    for vname, vaig, ok, vand, vlev in ex.map(_run_v, CHOICE_VIEWS):
                        if ok and vaig is not None:
                            maybe_update(vaig, vand, vlev, "choice", f"w{wave}_{vname}", is_escape=vname.startswith("K4"))
            vcost["choice_wall_s"] += time.monotonic() - t_p3

        # ---- Phase 4: Gate-Native SatRAR Burst (always / adaptive two-regime / off) ----
        pre_srar_gain = w_start_and - best_and
        fire_satrar = False
        if satrar_policy == "always":
            fire_satrar = True
        elif satrar_policy == "adaptive":
            # Two-Regime Adaptive Gate (derived from 5m ablation):
            # - Wave 1: fire to capture +12% Wave-1 boost & seed hotspots.tsv for SAT-Guided Window LNS
            # - Early high-slope waves (pre_srar_gain >= 60 and wave < 5): skip to maximize Choice wave velocity
            # - Saturation/late regime (wave >= 5 or pre_srar_gain < 60 or stall): activate SatRAR!
            fire_satrar = (wave == 1) or (wave >= 5) or (pre_srar_gain < 60) or (stall_waves >= 1)

        srar_wave_gain = 0
        if fire_satrar and time.monotonic() < deadline - 20:
            t_p4 = time.monotonic()
            srar_invocations += 1
            s_lim = min(14, max(8, int(deadline - time.monotonic() - 16)))
            s_aag = wdir / "srar.aag"
            s_aig = wdir / "srar.aig"
            s_pol = wdir / "srar_pol.aig"
            hs_tsv = wdir / "hotspots.tsv"
            sres = run_satrar(
                satrar_bin, abc_bin, best_aag, s_aag,
                seed=seed * 1000 + wave * 73, limit_s=s_lim,
                satrar_mode="stall_lookahead", pair_probes=16, stall_rounds=6, threads=8,
                dump_hotspots=hs_tsv,
            )
            vcost["satrar_opt_wall_s"] += float(sres.get("srar_s", 0.0))
            if hs_tsv.is_file() and hs_tsv.stat().st_size > 100:
                latest_hotspots = hs_tsv
            if s_aag.is_file():
                aag_to_aig(s_aag, s_aig)
                _, po, pdt = run_abc(abc_bin, f"&read {s_aig}; {SUPER}; &ps; &write {s_pol}; quit", timeout=45)
                vcost["satrar_pol_opt_s"] += pdt
                pps = parse_ps(po)
                if s_pol.is_file() and pps:
                    _, co, cdt = run_abc(abc_bin, f"&cec {w_base_aig} {s_pol}; quit", timeout=40)
                    vcost["satrar_pol_cec_s"] += cdt
                    vcost["satrar_cec_calls"] += 1
                    if "Networks are equivalent." in co:
                        srar_wave_gain = maybe_update(s_pol, pps[-1][0], pps[-1][1], "satrar", f"w{wave}_srar", is_escape=False)
                        srar_direct_saved += srar_wave_gain
            vcost["satrar_wall_s"] += time.monotonic() - t_p4

        wg = w_start_and - best_and
        stall_waves = 0 if wg >= 5 else (stall_waves + 1)
        srar_tag = f"srar=-{srar_wave_gain}" if fire_satrar else "srar=SKIP"
        print(f"  [{arm_name} s{seed} w{wave:02d}] t={time.monotonic()-t0:.1f}s | {w_start_and} -> {best_and}@{best_lev} (wave=-{wg}, {srar_tag}, total=-{start_and-best_and})", flush=True)

    # Final independent disk round-trip Golden &cec
    aig_to_aag(best_aig, best_aag)
    verify_aig = out_dir / f"{arm_name}_disk_verify.aig"
    aag_to_aig(best_aag, verify_aig)
    _, fout, fdt = run_abc(abc_bin, f"&cec {gold_aig} {verify_aig}; &read {verify_aig}; &ps; quit", timeout=180)
    final_cec = "Networks are equivalent." in fout
    fps = parse_ps(fout)
    if fps:
        best_and, best_lev = fps[-1]
    vcost["final_golden_cec_s"] = round(fdt, 2)
    wall_s = round(time.monotonic() - t0, 2)

    # Aggregate verification summary
    total_cec_cpu_s = (
        vcost["donor_cec_cpu_s"] + vcost["win_local_cec_cpu_s"] + vcost["win_global_cec_cpu_s"]
        + vcost["choice_cec_cpu_s"] + vcost["satrar_pol_cec_s"] + vcost["final_golden_cec_s"]
    )
    total_opt_cpu_s = (
        vcost["donor_opt_cpu_s"] + vcost["win_local_opt_cpu_s"] + vcost["win_global_opt_cpu_s"]
        + vcost["choice_opt_cpu_s"] + vcost["satrar_opt_wall_s"] + vcost["satrar_pol_opt_s"]
    )
    total_cec_calls = (
        vcost["donor_cec_calls"] + vcost["win_local_cec_calls"] + vcost["win_global_cec_calls"]
        + vcost["choice_cec_calls"] + vcost["satrar_cec_calls"] + 1
    )
    vcost["total_cec_cpu_s"] = round(total_cec_cpu_s, 2)
    vcost["total_opt_cpu_s"] = round(total_opt_cpu_s, 2)
    vcost["total_cec_calls"] = total_cec_calls
    vcost["cec_cpu_share_pct"] = round(100.0 * total_cec_cpu_s / max(0.01, total_cec_cpu_s + total_opt_cpu_s), 2)
    for k in list(vcost.keys()):
        if isinstance(vcost[k], float):
            vcost[k] = round(vcost[k], 2)

    res = {
        "arm": arm_name, "satrar_policy": satrar_policy, "enable_satrar": enable_satrar, "seed": seed,
        "start_and": start_and, "start_lev": start_lev,
        "best_and": best_and, "best_lev": best_lev,
        "saved": start_and - best_and, "waves": wave,
        "srar_invocations": srar_invocations, "srar_direct_saved": srar_direct_saved,
        "wall_s": wall_s, "final_cec_ok": final_cec, "ttt": ttt,
        "verification_cost": vcost, "timeline": timeline,
        "best_aag": str(best_aag),
    }
    (out_dir / "run_summary.json").write_text(json.dumps(res, indent=2), encoding="utf-8")
    print(f"*** [{arm_name} s{seed}] DONE: {start_and} -> {best_and}@{best_lev} (saved=-{start_and-best_and}, waves={wave}, cec={final_cec}, cec_share={vcost['cec_cpu_share_pct']}%, ttt={ttt}) ***\n", flush=True)
    return res


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--budget-s", type=int, default=300)
    ap.add_argument("--seeds", nargs="+", type=int, default=[1, 2, 3])
    ap.add_argument("--mode", choices=["full_vs_wo", "adaptive_vs_wo"], default="full_vs_wo")
    ap.add_argument("--out-dir", default="satrar-circuit-v2/results/stage9x_exp2_ablation_20261216")
    args = ap.parse_args()

    scratch = Path.home() / ".gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch"
    abc_bin = resolve_tool(None, "SATRAR_ABC_EXE", [scratch / "berkeley-abc/abc", Path("/opt/homebrew/bin/yosys-abc")])
    satrar_bin = resolve_tool(None, "SATRAR_V2_EXE", [ROOT / "satrar-circuit-v2/build-macos/satrar_v2"])
    win_bin = resolve_tool(None, "SATRAR_AIG_WINDOW_EXE", [ROOT / "satrar-circuit-v2/build-macos/aig_window"])
    mt_bin = resolve_tool(None, "SATRAR_MOCKTURTLE_KICK", [scratch / "mockturtle_kick"])
    eg_bin = resolve_tool(None, "SATRAR_EGRAPH_KICK", [scratch / "egraph_kick"])

    start_aag = ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b17_20261209/b17_abc_extreme_19701.aag"
    assert start_aag.is_file(), f"Missing {start_aag}"
    gold_aig = ROOT / "satrar-circuit-v2/results/stage9_benchmark_20261216/p3_b17_cont_4m/b17/b17_orig.aig"
    out_root = (ROOT / args.out_dir).resolve()
    out_root.mkdir(parents=True, exist_ok=True)

    targets = [19000, 18600, 18300, 18000] if args.budget_s >= 600 else [19000, 18600, 18300]
    arm_pairs = [("adaptive_satrar", "adaptive"), ("wo_satrar", "off")] if args.mode == "adaptive_vs_wo" else [("full", "always"), ("wo_satrar", "off")]
    primary_arm = arm_pairs[0][0]
    runs = []

    # Paired sequential execution across seeds
    for s in args.seeds:
        for arm_name, sp in arm_pairs:
            r = run_one_arm(
                arm_name=arm_name, satrar_policy=sp,
                start_aag=start_aag, gold_aig=gold_aig,
                out_dir=out_root / f"{arm_name}_s{s}",
                budget_s=args.budget_s, seed=s, targets=targets,
                abc_bin=abc_bin, satrar_bin=satrar_bin, win_bin=win_bin, mt_bin=mt_bin, eg_bin=eg_bin,
            )
            runs.append(r)

    # Aggregate paired stats
    by_arm = {k: [r for r in runs if r["arm"] == k] for k in (primary_arm, "wo_satrar")}
    paired_deltas = []
    for s in args.seeds:
        rf = next(r for r in by_arm[primary_arm] if r["seed"] == s)
        rw = next(r for r in by_arm["wo_satrar"] if r["seed"] == s)
        paired_deltas.append({"seed": s, f"{primary_arm}_and": rf["best_and"], "wo_satrar_and": rw["best_and"], "satrar_net_gain": rw["best_and"] - rf["best_and"]})

    agg = {}
    for arm, rlist in by_arm.items():
        ands = [r["best_and"] for r in rlist]
        saveds = [r["saved"] for r in rlist]
        agg[arm] = {
            "mean_and": round(statistics.mean(ands), 2),
            "std_and": round(statistics.stdev(ands), 2) if len(ands) > 1 else 0.0,
            "mean_saved": round(statistics.mean(saveds), 2),
            "all_cec_pass": all(r["final_cec_ok"] for r in rlist),
            "mean_waves": round(statistics.mean(r["waves"] for r in rlist), 2),
            "mean_srar_invocations": round(statistics.mean(r["srar_invocations"] for r in rlist), 2),
            "mean_srar_direct_saved": round(statistics.mean(r["srar_direct_saved"] for r in rlist), 2),
            "mean_cec_cpu_share_pct": round(statistics.mean(r["verification_cost"]["cec_cpu_share_pct"] for r in rlist), 2),
            "ttt_by_seed": {str(r["seed"]): r["ttt"] for r in rlist},
        }

    summary = {
        "circuit": "b17", "start_aag": str(start_aag), "budget_s": args.budget_s,
        "seeds": args.seeds, "targets": targets,
        "aggregate": agg, "paired": paired_deltas,
        "mean_satrar_net_gain": round(statistics.mean(d["satrar_net_gain"] for d in paired_deltas), 2),
        "runs": runs,
    }
    (out_root / "ablation_summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print("=== EXPERIMENT 2 SUMMARY ===")
    print(json.dumps({"aggregate": agg, "paired": paired_deltas, "mean_satrar_net_gain": summary["mean_satrar_net_gain"]}, indent=2))
    return 0 if all(r["final_cec_ok"] for r in runs) else 1


if __name__ == "__main__":
    raise SystemExit(main())
