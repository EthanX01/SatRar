#!/usr/bin/env python3
"""Stage 8F Evolutionary Compression Pipeline (SatRAR-AIG <-> Multi-Representation Escape Kicks <-> Choice Network Crossover):

Per generation:
  1. Parallel 5-way fast multi-representation kicks (if4_sop_fx, refactor_N15_z, mfs2_K4_W8_ed, mfs2_K6_W4_ed, synch2_resub)
     verified with fast incremental `&cec prev kick`.
  2. 8-thread Stage 8F SatRAR-AIG Greedy harvest + deep ABC structural polish + incremental `&cec` per kick.
  3. Multi-parent Choice Network Crossover (`fraig_store` + `fraig_restore; if -K 4 -a`) across all certified
     diverse parents + 8-thread SatRAR-AIG harvest + deep polish + incremental `&cec`.
  4. Bounded Ruin-and-Recreate kick (`&rrr2 -X 5 -Y 2 -M -1 -e -T <cap>`) from the fresh Choice basin +
     8-thread SatRAR-AIG harvest + deep polish + incremental `&cec`.
At the end of each circuit:
  - One independent end-to-end official UC Berkeley ABC `&cec` against the original ITC99 `.bench` golden file.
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
OUT_ROOT = ROOT / "satrar-circuit-v2/results/stage8f_evolve_20261211"
OUT_ROOT.mkdir(parents=True, exist_ok=True)

DEEP_POLISH = "&fraig; &dc2; &dc3; &resub -K 12 -N 2 -l; &dc2; &dch -f; &dc2; &resub -K 16 -N 3 -l; &dc2"

FAST_KICKS = [
    ("if4_sop_fx", "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2"),
    ("refactor_N15_z", "&put; refactor -N 15 -z; rewrite -z; balance; refactor -N 15 -z; dc2; &get; &fraig; &dc2"),
    ("mfs2_K4_W8_ed", "&put; if -K 4 -a; mfs2 -W 8 -M 800 -L 120 -e -d; strash; fraig; dc2; &get; &fraig; &dc2"),
    ("mfs2_K6_W4_ed", "&put; if -K 6 -a; mfs2 -W 4 -M 500 -L 120 -e -d; strash; fraig; dc2; &get; &fraig; &dc2"),
    ("synch2_resub", "&synch2; &dc2; &dc3; &resub -K 16 -N 3 -l; &dc2"),
]

CASES = [
    {
        "name": "b17",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
        "orig_aig": 27567,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8f_b17_escape_suite_20261210/b17_escape_suite_best.aag",
        "prev_record": 18934,
        "budget_s": 480,
        "srar_cap_s": 35,
        "rrr2_cap_s": 55,
        "final_reserve_s": 25,
    },
    {
        "name": "b18",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
        "orig_aig": 81710,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8e_record_loop_20261210/b18/b18_stage8e_record_best.aag",
        "prev_record": 53673,
        "budget_s": 900,
        "srar_cap_s": 65,
        "rrr2_cap_s": 90,
        "final_reserve_s": 45,
    },
    {
        "name": "b19",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
        "orig_aig": 163520,
        "input_aag": ROOT / "satrar-circuit-v2/results/stage8e_record_loop_20261210/b19/b19_stage8e_record_best.aag",
        "prev_record": 108591,
        "budget_s": 1200,
        "srar_cap_s": 110,
        "rrr2_cap_s": 120,
        "final_reserve_s": 90,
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


def run_satrar_greedy(in_aag: Path, out_aag: Path, seed: int, limit_s: int) -> dict:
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
        "--cec-shortlist", "4",
        "--checkpoint-every", "50",
        "--checkpoint-interval-seconds", "45",
        "--checkpoint-only-cec",
        "--multi-pass",
        "--compact-logs",
        "--limit-seconds", str(max(12, limit_s)),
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


def run_single_kick_abc(base_aig: Path, kname: str, kcmd: str, kdir: Path, timeout_s: int = 180) -> dict:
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
    if cec_ok and kick_aig.is_file() and kick_and > 0:
        aig_to_aag(kick_aig, kick_aag)
        return {
            "name": kname, "ok": True, "kick_aig": kick_aig, "kick_aag": kick_aag,
            "kick_and": kick_and, "kick_lev": kick_lev, "kick_s": round(dt, 2),
        }
    return {"name": kname, "ok": False, "kick_s": round(dt, 2)}


def run_circuit(c: dict, all_summaries: list[dict]) -> dict:
    name = c["name"]
    cdir = OUT_ROOT / name
    cdir.mkdir(parents=True, exist_ok=True)

    orig_aig = cdir / "orig_golden.aig"
    run_abc(f"read_bench {c['orig_bench']}; strash; &get; &write {orig_aig}; quit", timeout=180)
    assert orig_aig.is_file(), f"Failed creating golden orig.aig for {name}"

    best_aag = cdir / f"{name}_stage8f_best.aag"
    best_aig = cdir / f"{name}_stage8f_best.aig"
    shutil.copy2(c["input_aag"], best_aag)
    start_hdr = aag_to_aig(best_aag, best_aig)
    start_and = start_hdr["A"]
    best_and = start_and
    best_lev = -1

    # Maintain a rolling diverse archive of distinct certified AIGs for Choice Network Crossover
    archive: list[tuple[str, Path, int]] = [(f"start_{start_and}", best_aig, start_and)]

    t_start = time.monotonic()
    deadline = t_start + c["budget_s"]
    gen = 0
    gen_logs = []

    print(
        f"\n================ [{name}] Stage 8F START budget={c['budget_s']}s start={start_and} "
        f"(orig={c['orig_aig']}, prev_rec={c['prev_record']}) ================",
        flush=True,
    )

    while True:
        rem = deadline - time.monotonic()
        if rem <= c["final_reserve_s"] + 30:
            break
        gen += 1
        gdir = cdir / f"gen{gen:02d}"
        gdir.mkdir(parents=True, exist_ok=True)
        gen_base_aig = gdir / "gen_base.aig"
        shutil.copy2(best_aig, gen_base_aig)
        gen_start_and = best_and
        gen_events = []

        # Keep up to 3 best distinct historical parents + this generation's fresh survivors
        gen_pool: list[tuple[str, Path, int]] = [(f"g{gen}_base_{gen_start_and}", gen_base_aig, gen_start_and)]
        for aname, apath, aand in sorted(archive, key=lambda x: x[2])[:3]:
            if apath.is_file() and apath != best_aig and aand <= int(best_and * 1.02):
                gen_pool.append((aname, apath, aand))

        # --- Step 1: Parallel 5-way Fast Multi-Representation Kicks ---
        t_kicks = time.monotonic()
        kick_results = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(FAST_KICKS)) as ex:
            futs = [
                ex.submit(run_single_kick_abc, gen_base_aig, kname, kcmd, gdir / f"k_{kname}", 120)
                for kname, kcmd in FAST_KICKS
            ]
            for fut in futs:
                kick_results.append(fut.result())
        par_kick_s = time.monotonic() - t_kicks
        print(
            f"[{name} g{gen:02d} PAR-KICKS] {par_kick_s:.1f}s -> "
            + ", ".join(
                f"{r['name']}={r['kick_and']}({r['kick_s']}s)" if r["ok"] else f"{r['name']}=FAIL"
                for r in kick_results
            ),
            flush=True,
        )

        # --- Step 2: 8-thread SatRAR-AIG Greedy Harvest + Deep Polish on each valid kick ---
        for kidx, kr in enumerate(kick_results, 1):
            rem = deadline - time.monotonic()
            if rem <= c["final_reserve_s"] + 20:
                break
            if not kr["ok"]:
                continue
            kname = kr["name"]
            if kr["kick_and"] > int(best_and * 1.06):
                print(f"  [{name} g{gen:02d} {kname:15s}] skipped harvest (kick={kr['kick_and']} > +6%)", flush=True)
                continue
            kdir = gdir / f"k_{kname}"
            srar_aag = kdir / "02_srar.aag"
            srar_aig = kdir / "02_srar.aig"
            pol_aig = kdir / "03_pol.aig"
            pol_aag = kdir / "03_pol.aag"

            srar_lim = int(min(c["srar_cap_s"], max(12, rem - c["final_reserve_s"] - 15)))
            srar_res = run_satrar_greedy(kr["kick_aag"], srar_aag, seed=gen * 100 + kidx * 17, limit_s=srar_lim)
            (kdir / "02_srar.log").write_text(srar_res["log"], encoding="utf-8")
            hdr = aag_to_aig(srar_aag if srar_aag.is_file() else kr["kick_aag"], srar_aig)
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
                if pol_and <= int(best_and * 1.025):
                    gen_pool.append((f"g{gen}_{kname}", pol_aig, pol_and))
                if pol_and < best_and:
                    best_and = pol_and
                    best_lev = pol_lev
                    shutil.copy2(pol_aag, best_aag)
                    shutil.copy2(pol_aig, best_aig)
            ev = {
                "step": kname, "kick_and": kr["kick_and"], "kick_s": kr["kick_s"],
                "srar_and": srar_and, "srar_delta": kr["kick_and"] - srar_and, "srar_s": srar_res["srar_s"],
                "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                "cec_inc_ok": cec_ok, "best_and": best_and, "opt_line": srar_res["opt_line"],
                "timing_line": srar_res["timing_line"],
            }
            gen_events.append(ev)
            print(
                f"  [{name} g{gen:02d} {kname:15s}] kick={kr['kick_and']} -> srar={srar_and}(-{kr['kick_and']-srar_and}, {srar_res['srar_s']:4.1f}s) "
                f"-> pol={pol_and}(lev={pol_lev}, {pol_s:4.1f}s) | best={best_and} | cec={cec_ok}",
                flush=True,
            )

        # --- Step 3: Multi-Parent Choice Network Crossover + 8-thread SatRAR Harvest ---
        rem = deadline - time.monotonic()
        if len(gen_pool) >= 2 and rem > c["final_reserve_s"] + 25:
            csub = gdir / "choice_crossover"
            csub.mkdir(parents=True, exist_ok=True)
            # Deduplicate parent paths and cap to 10 parents for fast fraig_restore
            unique_pool = []
            seen_p = set()
            for pname, ppath, pand in gen_pool:
                if str(ppath) not in seen_p and ppath.is_file():
                    seen_p.add(str(ppath))
                    unique_pool.append((pname, ppath, pand))
            unique_pool = unique_pool[:10]

            ch_aig = csub / "01_choice.aig"
            ch_aag = csub / "01_choice.aag"
            ch_srar_aag = csub / "02_srar.aag"
            ch_srar_aig = csub / "02_srar.aig"
            ch_pol_aig = csub / "03_pol.aig"
            ch_pol_aag = csub / "03_pol.aag"

            store_cmds = "; ".join(f"read_aiger {p}; fraig_store" for _, p, _ in unique_pool)
            _, cout, ch_s = run_abc(
                f"{store_cmds}; fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}; &ps; "
                f"&write {ch_aig}; &cec {gen_base_aig} {ch_aig}; quit",
                timeout=240,
            )
            (csub / "01_choice.log").write_text(cout, encoding="utf-8")
            cps = parse_ps(cout)
            ch_and, ch_lev = cps[-1] if cps else (-1, -1)
            ch_cec = "Networks are equivalent." in cout
            if ch_cec and ch_aig.is_file() and ch_and > 0:
                aig_to_aag(ch_aig, ch_aag)
                rem2 = deadline - time.monotonic()
                srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 10)))
                srar_res = run_satrar_greedy(ch_aag, ch_srar_aag, seed=gen * 100 + 77, limit_s=srar_lim)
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
                    archive.append((f"g{gen}_choice", ch_pol_aig, pol_and))
                    if pol_and < best_and:
                        best_and = pol_and
                        best_lev = pol_lev
                        shutil.copy2(ch_pol_aag, best_aag)
                        shutil.copy2(ch_pol_aig, best_aig)
                gen_events.append({
                    "step": "choice_crossover", "parents": len(unique_pool),
                    "choice_and": ch_and, "choice_s": round(ch_s, 2),
                    "srar_and": hdr["A"], "srar_delta": ch_and - hdr["A"], "srar_s": srar_res["srar_s"],
                    "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                    "cec_inc_ok": pol_cec, "best_and": best_and, "opt_line": srar_res["opt_line"],
                })
                print(
                    f"  [{name} g{gen:02d} CHOICE({len(unique_pool):2d}p)   ] choice={ch_and}({ch_s:4.1f}s) "
                    f"-> srar={hdr['A']}(-{ch_and-hdr['A']}, {srar_res['srar_s']:4.1f}s) "
                    f"-> pol={pol_and}(lev={pol_lev}, {pol_s:4.1f}s) | best={best_and} | cec={pol_cec}",
                    flush=True,
                )

        # --- Step 4: Bounded Ruin-and-Recreate (&rrr2) from fresh Choice basin + 8-thread SatRAR Harvest ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + c["rrr2_cap_s"] + 25:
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
                f"&read {r_in}; &ps; &rrr2 -X 5 -Y 2 -M -1 -e -T {c['rrr2_cap_s']}; &fraig; &dc2; &ps; "
                f"&write {r_aig}; &cec {r_in} {r_aig}; quit",
                timeout=c["rrr2_cap_s"] + 150,
            )
            (rdir / "01_rrr2.log").write_text(rout, encoding="utf-8")
            rps = parse_ps(rout)
            r_and, r_lev = rps[-1] if len(rps) >= 2 else (-1, -1)
            r_cec = "Networks are equivalent." in rout
            if r_cec and r_aig.is_file() and r_and > 0:
                aig_to_aag(r_aig, r_aag)
                rem2 = deadline - time.monotonic()
                srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 10)))
                srar_res = run_satrar_greedy(r_aag, r_srar_aag, seed=gen * 100 + 99, limit_s=srar_lim)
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
                    archive.append((f"g{gen}_rrr2", r_pol_aig, pol_and))
                    if pol_and < best_and:
                        best_and = pol_and
                        best_lev = pol_lev
                        shutil.copy2(r_pol_aag, best_aag)
                        shutil.copy2(r_pol_aig, best_aig)
                gen_events.append({
                    "step": "rrr2_boost", "rrr2_and": r_and, "rrr2_s": round(r_s, 2),
                    "srar_and": hdr["A"], "srar_delta": r_and - hdr["A"], "srar_s": srar_res["srar_s"],
                    "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                    "cec_inc_ok": pol_cec, "best_and": best_and, "opt_line": srar_res["opt_line"],
                })
                print(
                    f"  [{name} g{gen:02d} RRR2-BOOST    ] rrr2={r_and}({r_s:4.1f}s) "
                    f"-> srar={hdr['A']}(-{r_and-hdr['A']}, {srar_res['srar_s']:4.1f}s) "
                    f"-> pol={pol_and}(lev={pol_lev}, {pol_s:4.1f}s) | best={best_and} | cec={pol_cec}",
                    flush=True,
                )

        # Keep archive top-6 best distinct certified AIGs
        for pname, ppath, pand in gen_pool:
            if ppath.is_file() and ppath != gen_base_aig:
                archive.append((pname, ppath, pand))
        dedup_arch = {}
        for an, ap, aa in sorted(archive, key=lambda x: x[2]):
            if str(ap) not in dedup_arch:
                dedup_arch[str(ap)] = (an, ap, aa)
        archive = list(dedup_arch.values())[:6]

        elapsed_now = time.monotonic() - t_start
        gen_logs.append({
            "gen": gen, "elapsed_s": round(elapsed_now, 2),
            "gen_start_and": gen_start_and, "gen_end_best_and": best_and,
            "gen_delta": gen_start_and - best_and, "events": gen_events,
        })
        print(
            f"--- [{name} g{gen:02d} SUMMARY] t={elapsed_now:.1f}s | {gen_start_and} -> {best_and} "
            f"(gen_delta=-{gen_start_and-best_and}, total_vs_start={best_and-start_and:+d}) ---",
            flush=True,
        )

        # Live checkpoint of summary.json
        cur_rec = {
            "circuit": name, "orig_aig": c["orig_aig"], "start_and": start_and,
            "prev_record": c["prev_record"], "best_and": best_and, "best_lev": best_lev,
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
        "prev_record": c["prev_record"],
        "best_and": best_and,
        "best_lev": best_lev,
        "best_latches": fin_hdr["L"],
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
        f"================ [{name}] Stage 8F DONE in {total_wall:.1f}s | {start_and} -> {best_and} "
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
    print("ALL STAGE 8F EVOLUTIONARY RUNS COMPLETED!", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
