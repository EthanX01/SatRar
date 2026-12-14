#!/usr/bin/env python3
"""Stage 8G Evolutionary Compression Pipeline (Vetted P1 + P2 + P3):

Improvements over Stage 8F:
  P1 (Smart Scheduling):
    - Parallel 4 fast kicks (if4_sop_fx, refactor_N15_z, mfs2_K4_W8_ed, synch2_resub) + bounded deepsyn_I1.
    - Pre-collapse bloated kicks (`kick_and > best_and`) with `&dc2; &resub -K 12 -N 2 -l; &dc2` BEFORE SatRAR.
    - Harvest ONLY the Top 2 kicks (smallest post-collapse ANDs) with adaptive caps, leaving guaranteed time
      for Choice Network + `&rrr2` in every generation (b19 fits ~3 generations in 20m instead of 1!).
    - Tracks `pure_no_rrr2_best` separately from `best_and` for transparent attribution.
  P2 (Choice Network + Dual Extractor + Best-Parent Guard):
    - Selects up to 5-6 smallest diverse parents within `+1.0%` of `best_and` (always includes `best_and`).
    - Runs BOTH extractors on the same `fraig_restore` choice network:
        (A) `if -K 4 -a; strash; fraig; dc2; &get`
        (B) `rewrite -z; refactor -z; balance; rewrite -z; &get; &dc2`
      and keeps the smaller AND count.
    - Best-Parent Guard: if Choice output does not beat the best parent, discard without wasting SatRAR.
  P3 (Bounded 512-bit Sim-Filtered 2-Literal SrarGate):
    - Passes `--max-pair-probes 16` (only active on `releaseHint >= 2` pins, zero slowdown on MFFC=1 pins).
"""

from __future__ import annotations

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

BIN = ROOT / "satrar-circuit-v2/build-macos/satrar_v2"
ABC = Path(
    os.environ.get(
        "SATRAR_ABC_EXE",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/berkeley-abc/abc",
    )
)
OUT_ROOT = ROOT / "satrar-circuit-v2/results/stage8g_evolve_20261213"
OUT_ROOT.mkdir(parents=True, exist_ok=True)

FAST_COLLAPSE = "&dc2; &resub -K 12 -N 2 -l; &dc2"
DEEP_POLISH = "&fraig; &dc2; &dc3; &resub -K 12 -N 2 -l; &dc2; &dch -f; &dc2; &resub -K 16 -N 3 -l; &dc2"

FAST_KICKS = [
    ("if4_sop_fx", "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2"),
    ("refactor_N15_z", "&put; refactor -N 15 -z; rewrite -z; balance; refactor -N 15 -z; dc2; &get; &fraig; &dc2"),
    ("mfs2_K4_W8_ed", "&put; if -K 4 -a; mfs2 -W 8 -M 800 -L 120 -e -d; strash; fraig; dc2; &get; &fraig; &dc2"),
    ("synch2_resub", "&synch2; &dc2; &dc3; &resub -K 16 -N 3 -l; &dc2"),
]

CASES = [
    {
        "name": "b17",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
        "orig_aig": 27567,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8f_evolve_20261211/b17/b17_stage8f_best.aag",
        "budget_s": 480,
        "srar_cap_s": 35,
        "rrr2_cap_s": 55,
        "deepsyn_timeout_s": 55,
        "final_reserve_s": 20,
    },
    {
        "name": "b18",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
        "orig_aig": 81710,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8f_evolve_20261211/b18/b18_stage8f_best.aag",
        "budget_s": 900,
        "srar_cap_s": 60,
        "rrr2_cap_s": 90,
        "deepsyn_timeout_s": 75,
        "final_reserve_s": 40,
    },
    {
        "name": "b19",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
        "orig_aig": 163520,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8f_evolve_20261211/b19/b19_stage8f_best.aag",
        "budget_s": 1200,
        "srar_cap_s": 85,
        "rrr2_cap_s": 110,
        "deepsyn_timeout_s": 90,
        "final_reserve_s": 120,
    },
]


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
        assert lhs > r0 >= r1 >= 0
        buf.extend(enc(lhs - r0))
        buf.extend(enc(r0 - r1))
    aig_path.write_bytes(bytes(buf))
    return {"M": M, "I": I, "L": L, "O": O, "A": A}


def run_abc(cmd: str, timeout: int = 240) -> tuple[int, str, float]:
    t0 = time.monotonic()
    try:
        p = subprocess.run([str(ABC), "-c", cmd], capture_output=True, text=True, timeout=timeout)
        dt = time.monotonic() - t0
        clean = re.sub(r"\x1b\[[0-9;]*m", "", p.stdout + "\n" + p.stderr)
        return p.returncode, clean, dt
    except subprocess.TimeoutExpired:
        return -1, "TIMEOUT", time.monotonic() - t0


def parse_ps(clean: str) -> list[tuple[int, int]]:
    return [(int(a), int(l)) for a, l in re.findall(r"\band\s*=\s*(\d+)\s+lev\s*=\s*(\d+)", clean)]


def run_satrar_greedy(in_aag: Path, out_aag: Path, seed: int, limit_s: int, pair_probes: int = 16) -> dict:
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
        "--max-pair-probes", str(pair_probes),
        "--cec-shortlist", "4",
        "--checkpoint-every", "50",
        "--checkpoint-interval-seconds", "45",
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
    return {"srar_s": round(dt, 2), "opt_line": opt_line, "timing_line": timing_line, "hist_line": hist_line, "log": log}


def run_single_kick_and_precollapse(
    base_aig: Path, base_and: int, kname: str, kcmd: str, kdir: Path, timeout_s: int
) -> dict:
    kdir.mkdir(parents=True, exist_ok=True)
    kick_aig = kdir / "01_kick.aig"
    kick_aag = kdir / "01_kick.aag"
    rc, out, dt = run_abc(
        f"&read {base_aig}; &ps; {kcmd}; &ps; &write {kick_aig}; &cec {base_aig} {kick_aig}; quit",
        timeout=timeout_s,
    )
    (kdir / "01_kick.log").write_text(out, encoding="utf-8")
    ps = parse_ps(out)
    cec_ok = "Networks are equivalent." in out
    kick_and, kick_lev = ps[-1] if len(ps) >= 2 else (-1, -1)
    if not (cec_ok and kick_aig.is_file() and kick_and > 0):
        return {"name": kname, "ok": False, "kick_s": round(dt, 2)}

    # P1: Pre-collapse bloated kicks (`kick_and > base_and`) BEFORE SatRAR!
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
        "name": kname, "ok": True,
        "kick_and": kick_and, "kick_s": round(dt, 2),
        "col_aig": col_aig, "col_aag": kick_aag,
        "col_and": col_and, "col_lev": col_lev, "col_s": round(col_s, 2),
    }


def run_circuit(c: dict, all_summaries: list[dict]) -> dict:
    name = c["name"]
    cdir = OUT_ROOT / name
    cdir.mkdir(parents=True, exist_ok=True)

    orig_aig = cdir / "orig_golden.aig"
    run_abc(f"read_bench {c['orig_bench']}; strash; &get; &write {orig_aig}; quit", timeout=180)
    assert orig_aig.is_file(), f"Failed creating golden orig.aig for {name}"

    best_aag = cdir / f"{name}_stage8g_best.aag"
    best_aig = cdir / f"{name}_stage8g_best.aig"
    shutil.copy2(c["input_aag"], best_aag)
    start_hdr = aag_to_aig(best_aag, best_aig)
    start_and = start_hdr["A"]
    best_and = start_and
    best_lev = -1
    pure_no_rrr2_best = start_and

    # Rolling diverse archive: (family, tag, path, and_count)
    archive: list[tuple[str, str, Path, int]] = [("base", f"start_{start_and}", best_aig, start_and)]

    t_start = time.monotonic()
    deadline = t_start + c["budget_s"]
    gen = 0
    gen_logs = []

    print(
        f"\n================ [{name}] Stage 8G START budget={c['budget_s']}s start={start_and} "
        f"(orig={c['orig_aig']}) ================",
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
        shutil.copy2(best_aig, gen_base_aig)
        gen_start_and = best_and
        gen_events = []

        # Reserve time for Choice + RRR2 upfront so harvests never starve them!
        rrr2_reserve = c["rrr2_cap_s"] + 45
        choice_reserve = 55

        # --- Step 1: Parallel 4 fast kicks + bounded deepsyn_I1 ---
        kick_list = list(FAST_KICKS)
        if rem > c["final_reserve_s"] + rrr2_reserve + c["deepsyn_timeout_s"] + 60:
            ds_t = max(25, c["deepsyn_timeout_s"] - 15)
            kick_list.append(("deepsyn_I1", f"&deepsyn -I 1 -T {ds_t} -S {gen * 7 + 3}; &fraig; &dc2"))

        t_kicks = time.monotonic()
        kick_results = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(kick_list)) as ex:
            futs = [
                ex.submit(
                    run_single_kick_and_precollapse,
                    gen_base_aig, gen_start_and, kname, kcmd, gdir / f"k_{kname}",
                    c["deepsyn_timeout_s"] if kname == "deepsyn_I1" else 90,
                )
                for kname, kcmd in kick_list
            ]
            for fut in futs:
                kick_results.append(fut.result())
        par_kick_s = time.monotonic() - t_kicks
        print(
            f"[{name} g{gen:02d} PAR-KICKS] {par_kick_s:.1f}s -> "
            + ", ".join(
                f"{r['name']}={r['kick_and']}->{r['col_and']}({r['kick_s']}+{r['col_s']}s)"
                if r["ok"] else f"{r['name']}=FAIL"
                for r in kick_results
            ),
            flush=True,
        )

        # Collect valid kicks sorted by smallest post-collapse AND count
        valid_kicks = sorted([r for r in kick_results if r["ok"]], key=lambda r: r["col_and"])
        gen_pool: list[tuple[str, str, Path, int]] = [("base", f"g{gen}_base", gen_base_aig, gen_start_and)]
        # Non-harvested collapsed kicks within +1.0% still enter Choice pool as diverse parents!
        for r in valid_kicks[2:]:
            if r["col_and"] <= int(best_and * 1.01):
                gen_pool.append((r["name"], f"g{gen}_{r['name']}_col", r["col_aig"], r["col_and"]))

        # --- Step 2: P1 Harvest ONLY Top 2 Kicks (with P3 --max-pair-probes 16) ---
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
            if cec_ok and pol_aig.is_file():
                aig_to_aag(pol_aig, pol_aag)
                gen_pool.append((kname, f"g{gen}_{kname}", pol_aig, pol_and))
                if kname != "deepsyn_I1" and pol_and < pure_no_rrr2_best:
                    pure_no_rrr2_best = pol_and
                if pol_and < best_and:
                    best_and = pol_and
                    best_lev = pol_lev
                    shutil.copy2(pol_aag, best_aag)
                    shutil.copy2(pol_aig, best_aig)
            gen_events.append({
                "step": kname, "kick_and": kr["kick_and"], "col_and": kr["col_and"],
                "srar_and": srar_and, "srar_delta": kr["col_and"] - srar_and, "srar_s": srar_res["srar_s"],
                "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                "cec_inc_ok": cec_ok, "best_and": best_and,
                "opt_line": srar_res["opt_line"], "hist_line": srar_res["hist_line"], "timing_line": srar_res["timing_line"],
            })
            print(
                f"  [{name} g{gen:02d} TOP{rank_idx} {kname:13s}] col={kr['col_and']} -> srar={srar_and}(-{kr['col_and']-srar_and}, {srar_res['srar_s']:4.1f}s) "
                f"-> pol={pol_and}(lev={pol_lev}, {pol_s:4.1f}s) | best={best_and} | cec={cec_ok}",
                flush=True,
            )

        # --- Step 3: P2 Choice Network (Diverse Top 5-6 within +1.0%, Dual Extractor, Best-Parent Guard!) ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 25:
            # Merge gen_pool + best historical archive parents, deduplicate by family (keeping smallest per family) + best overall
            cand_pool = list(gen_pool) + [a for a in archive if a[2].is_file()]
            cand_pool = [x for x in cand_pool if x[2].is_file() and x[3] <= int(best_and * 1.01)]
            cand_pool.sort(key=lambda x: x[3])
            chosen_parents: list[tuple[str, str, Path, int]] = []
            seen_paths: set[str] = set()
            seen_fams: set[str] = set()
            # Always include best_aig first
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

                # Dual extractor on the exact same choice network (A: if -K 4 -a, B: classic rewrite/refactor/balance)
                best_ch_and = 10**9
                best_ch_lev = -1
                best_ch_aig: Path | None = None
                best_ch_tag = ""
                ch_total_s = 0.0
                for ename, ecmd in [
                    ("if4", f"fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                    ("rw_rf", f"fraig_restore; rewrite -z; refactor -z; balance; rewrite -z; &get; {DEEP_POLISH}"),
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

                # Best-Parent Guard: only harvest if Choice improved over best_parent_and!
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
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}p,{best_ch_tag:5s})] choice={best_ch_and}({ch_total_s:4.1f}s) "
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

        # --- Step 4: Reserved Bounded &rrr2 + 8-thread SatRAR Harvest (P3 --max-pair-probes 16) ---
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
                    f"  [{name} g{gen:02d} RRR2-BOOST     ] rrr2={r_and}({r_s:4.1f}s) "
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
            "best_and": best_and, "best_lev": best_lev, "pure_no_rrr2_best": pure_no_rrr2_best,
            "best_aag": str(best_aag), "elapsed_s": round(elapsed_now, 2), "generations": gen_logs,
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
        "generations": gen_logs,
    }
    print(
        f"================ [{name}] Stage 8G DONE in {total_wall:.1f}s | {start_and} -> {best_and} "
        f"(lev={best_lev}, delta={best_and-start_and:+d}, vs orig -{rec['reduction_vs_orig_pct']:.2f}%) "
        f"| FINAL GOLDEN CEC={final_cec_ok} ({fcec_s:.1f}s) ================\n",
        flush=True,
    )
    return rec


def main() -> int:
    all_summaries: list[dict] = []
    for c in CASES:
        rec = run_circuit(c, all_summaries)
        all_summaries.append(rec)
        (OUT_ROOT / "summary.json").write_text(json.dumps(all_summaries, indent=2), encoding="utf-8")
    print("ALL STAGE 8G EVOLUTIONARY RUNS COMPLETED!", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
