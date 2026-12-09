#!/usr/bin/env python3
"""Parallel extreme AIG/AAG compression benchmark using official UC Berkeley ABC.

Runs Wave 1 (18 distinct ABC AIG optimization methods & combos in parallel) and
Wave 2 (6 deep multi-engine endgame combos starting from the Wave 1 champion).
Every single output is independently verified with `&cec` against original b17.bench.
Exports both binary `.aig` and ASCII `.aag` for the champion and verifies `.aag` too.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import csv
import json
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple


RESYN2 = "balance; rewrite; refactor; balance; rewrite; rewrite -z; balance; refactor -z; rewrite -z; balance"
RESYN2RS = (
    "balance; resub -K 6; rewrite; resub -K 6 -N 2; refactor; resub -K 8; "
    "balance; resub -K 8 -N 2; rewrite; resub -K 10; rewrite -z; resub -K 10 -N 2; "
    "balance; resub -K 12; refactor -z; resub -K 12 -N 2; rewrite -z; balance"
)
COMPRESS2RS = (
    "balance -l; resub -K 6 -l; rewrite -l; resub -K 6 -N 2 -l; refactor -l; resub -K 8 -l; "
    "balance -l; resub -K 8 -N 2 -l; rewrite -l; resub -K 10 -l; rewrite -z -l; resub -K 10 -N 2 -l; "
    "balance -l; resub -K 12 -l; refactor -z -l; resub -K 12 -N 2 -l; rewrite -z -l; balance -l"
)


def aig_to_aag(aig_path: Path, aag_path: Path) -> Dict[str, int]:
    """Decode binary AIGER (.aig) into standard ASCII AIGER (.aag)."""
    data = aig_path.read_bytes()
    pos = data.index(b"\n")
    header = data[:pos].decode("ascii").split()
    if header[0] != "aig":
        raise RuntimeError(f"Expected binary 'aig' header in {aig_path}, got {header[0]!r}")
    M, I, L, O, A = map(int, header[1:6])
    pos += 1

    latches: List[str] = []
    for _ in range(L):
        nl = data.index(b"\n", pos)
        latches.append(data[pos:nl].decode("ascii"))
        pos = nl + 1

    outputs: List[str] = []
    for _ in range(O):
        nl = data.index(b"\n", pos)
        outputs.append(data[pos:nl].decode("ascii"))
        pos = nl + 1

    def read_varint(buf: bytes, idx: int) -> Tuple[int, int]:
        val = 0
        shift = 0
        while True:
            b = buf[idx]
            idx += 1
            val |= (b & 0x7F) << shift
            if (b & 0x80) == 0:
                return val, idx
            shift += 7

    ands: List[Tuple[int, int, int]] = []
    for i in range(A):
        lhs = 2 * (I + L + 1 + i)
        d0, pos = read_varint(data, pos)
        rhs0 = lhs - d0
        d1, pos = read_varint(data, pos)
        rhs1 = rhs0 - d1
        ands.append((lhs, rhs0, rhs1))

    # Preserve ASCII symbol table lines (i/l/o) and drop any binary comment tail after 'c\n'.
    tail_bytes = data[pos:]
    sym_lines: List[str] = []
    for raw_line in tail_bytes.split(b"\n"):
        if raw_line == b"c":
            break
        if raw_line and raw_line[:1] in (b"i", b"l", b"o", b"b", b"j", b"f"):
            sym_lines.append(raw_line.decode("ascii", errors="ignore"))

    with aag_path.open("w", encoding="ascii") as out:
        out.write(f"aag {M} {I} {L} {O} {A}\n")
        for i in range(I):
            out.write(f"{2 * (i + 1)}\n")
        for i, lat in enumerate(latches):
            q_lit = 2 * (I + 1 + i)
            out.write(f"{q_lit} {lat}\n")
        for o_lit in outputs:
            out.write(f"{o_lit}\n")
        for lhs, r0, r1 in ands:
            out.write(f"{lhs} {r0} {r1}\n")
        for s in sym_lines:
            out.write(s + "\n")

    return {"M": M, "I": I, "L": L, "O": O, "A": A}


def inspect_aig(abc: Path, aig_path: Path) -> Tuple[Optional[int], Optional[int]]:
    proc = subprocess.run(
        [str(abc), "-c", f"&read {aig_path}; &ps; quit"],
        capture_output=True,
        text=True,
        timeout=60,
    )
    txt = re.sub(r"\x1b\[[0-9;]*m", "", proc.stdout + "\n" + proc.stderr)
    m = re.search(r"\band\s*=\s*(\d+)\s+lev\s*=\s*(\d+)", txt)
    if not m:
        return None, None
    return int(m.group(1)), int(m.group(2))


def verify_cec(abc: Path, orig_aig: Path, cand_aig: Path) -> Tuple[bool, float]:
    t0 = time.monotonic()
    proc = subprocess.run(
        [str(abc), "-c", f"&cec {orig_aig} {cand_aig}; quit"],
        capture_output=True,
        text=True,
        timeout=180,
    )
    dt_s = time.monotonic() - t0
    txt = proc.stdout + "\n" + proc.stderr
    ok = proc.returncode == 0 and "Networks are equivalent" in txt and "NOT EQUIVALENT" not in txt.upper()
    return ok, dt_s


def run_job(
    abc: Path,
    orig_aig: Path,
    start_aig: Path,
    outdir: Path,
    name: str,
    family: str,
    desc: str,
    commands: str,
    is_gia: bool,
    timeout_s: int,
) -> Dict[str, object]:
    jdir = outdir / name
    jdir.mkdir(parents=True, exist_ok=True)
    out_aig = jdir / f"{name}.aig"
    script_path = jdir / "run.abc"
    log_path = jdir / "abc.log"

    if is_gia:
        script = f"&read {start_aig}\n&ps\n{commands}\n&ps\n&write {out_aig}\nquit\n"
    else:
        script = f"read_aiger {start_aig}\nprint_stats\n{commands}\nprint_stats\n&get\n&write {out_aig}\nquit\n"
    script_path.write_text(script, encoding="utf-8")

    t0 = time.monotonic()
    timed_out = False
    try:
        proc = subprocess.run(
            [str(abc), "-f", str(script_path)],
            capture_output=True,
            text=True,
            timeout=timeout_s,
        )
        rc = proc.returncode
        log_text = proc.stdout + "\n" + proc.stderr
    except subprocess.TimeoutExpired as ex:
        timed_out = True
        rc = -1
        log_text = ((ex.stdout or b"").decode("utf-8", errors="replace") if isinstance(ex.stdout, bytes) else (ex.stdout or "")) + "\nTIMEOUT\n"
    wall_s = time.monotonic() - t0
    log_path.write_text(log_text, encoding="utf-8")

    if timed_out or rc != 0 or not out_aig.is_file():
        return {
            "name": name,
            "family": family,
            "desc": desc,
            "ok": False,
            "status": "TIMEOUT" if timed_out else f"FAIL(rc={rc})",
            "and": None,
            "lev": None,
            "wall_s": round(wall_s, 2),
            "cec": "SKIPPED",
            "cec_s": 0.0,
            "aig": str(out_aig),
        }

    and_n, lev = inspect_aig(abc, out_aig)
    eq, cec_s = verify_cec(abc, orig_aig, out_aig)
    return {
        "name": name,
        "family": family,
        "desc": desc,
        "ok": bool(eq and and_n is not None),
        "status": "OK" if eq else "CEC_FAIL",
        "and": and_n,
        "lev": lev,
        "wall_s": round(wall_s, 2),
        "cec": "equivalent" if eq else "FAILED",
        "cec_s": round(cec_s, 2),
        "aig": str(out_aig),
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--input", required=True)
    ap.add_argument("--abc", required=True)
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--workers", type=int, default=8)
    ap.add_argument("--wave1-time", type=int, default=120, help="Per-engine time budget for Wave 1 timed engines.")
    ap.add_argument("--wave2-time", type=int, default=180, help="Per-engine time budget for Wave 2 timed engines.")
    ap.add_argument("--genlib", default=None)
    args = ap.parse_args()

    abc = Path(args.abc).resolve()
    inp = Path(args.input).resolve()
    outdir = Path(args.outdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)

    t_global = time.monotonic()

    # Step 0: Export original bench -> orig.aig
    orig_aig = outdir / "orig.aig"
    subprocess.run(
        [str(abc), "-c", f"read_bench {inp}; strash; &get; &write {orig_aig}; quit"],
        check=True,
        capture_output=True,
        text=True,
    )
    orig_and, orig_lev = inspect_aig(abc, orig_aig)
    print(f"[orig] {inp.name} -> orig.aig: and={orig_and} lev={orig_lev}", flush=True)

    w1_t = args.wave1_time
    wave1_jobs = [
        ("w1_01_resyn2", "Classic", "resyn2 (1x)", RESYN2, False, 120),
        ("w1_02_resyn2rs", "Classic", "resyn2rs (area, no -l)", RESYN2RS, False, 120),
        ("w1_03_compress2rs", "Classic", "compress2rs (level-preserving)", COMPRESS2RS, False, 120),
        ("w1_04_dc2_x3", "Classic", "dc2 -b; dc2; dc2", "dc2 -b; dc2; dc2", False, 120),
        ("w1_05_fraig_r2rs_dc2", "Classic+SAT", "fraig; resyn2rs; dc2; resyn2rs", f"fraig; {RESYN2RS}; dc2; {RESYN2RS}", False, 150),
        ("w1_06_drwsat_combo", "Classic+SAT", "drwsat; resyn2rs; drwsat; dc2", f"drwsat; {RESYN2RS}; drwsat; dc2", False, 150),
        ("w1_07_orchestrate", "Classic", "orchestrate -K 12 -N 2 -F 2 -l; resyn2rs; dc2", f"orchestrate -K 12 -N 2 -F 2 -l; {RESYN2RS}; dc2", False, 150),
        ("w1_08_fx_strash", "SOP+Classic", "fx; strash; resyn2rs; dc2", f"fx; strash; {RESYN2RS}; dc2", False, 150),
        ("w1_09_lut6_mfs2", "LUT+ODC", "resyn2rs; (if -K 6 -a; mfs2 -W 4 -M 500 -L 200; strash; dc2; resyn2rs)x2", f"{RESYN2RS}; if -K 6 -a; mfs2 -W 4 -M 500 -L 200; strash; dc2; {RESYN2RS}; if -K 6 -a; mfs2 -W 4 -M 500 -L 200; strash; dc2; {RESYN2RS}", False, 200),
        ("w1_10_lut4_mfs2", "LUT+ODC", "fraig; resyn2rs; (if -K 4 -a; mfs2 -W 4 -M 500 -L 200; strash; dc2; resyn2rs)x2", f"fraig; {RESYN2RS}; if -K 4 -a; mfs2 -W 4 -M 500 -L 200; strash; dc2; {RESYN2RS}; if -K 4 -a; mfs2 -W 4 -M 500 -L 200; strash; dc2; {RESYN2RS}", False, 200),
        ("w1_11_classic_iter5", "Classic", "fraig; (resyn2rs; dc2; compress2rs)x5", f"fraig; {RESYN2RS}; dc2; {COMPRESS2RS}; {RESYN2RS}; dc2; {COMPRESS2RS}; {RESYN2RS}; dc2; {COMPRESS2RS}; {RESYN2RS}; dc2; {COMPRESS2RS}; {RESYN2RS}; dc2; {COMPRESS2RS}", False, 200),
        ("w1_12_gia_syn234", "GIA", "&fraig; &syn2; &syn3; &syn4; &dc2; &dc3; &fraig", "&fraig; &syn2; &syn3; &syn4; &dc2; &dc3; &fraig", True, 150),
        ("w1_13_gia_dc23_resub", "GIA", "&fraig; &dc2; &dc3; &resub -K 12 -N 2 -l; &dc2; &dc3", "&fraig; &dc2; &dc3; &resub -K 12 -N 2 -l; &dc2; &dc3", True, 150),
        ("w1_14_gia_sresub", "GIA+SAT", "&fraig; &syn3; &dc2; &sresub -c 200; &dc2", "&fraig; &syn3; &dc2; &sresub -c 200; &dc2", True, 180),
        ("w1_15_gia_deepsyn", "GIA+DeepSyn", f"&fraig; &dc2; &deepsyn -I 100 -T {w1_t} -v; &fraig; &dc2", f"&fraig; &dc2; &deepsyn -I 100 -T {w1_t} -v; &fraig; &dc2", True, w1_t + 60),
        ("w1_16_gia_deepsyn_s7", "GIA+DeepSyn", f"&fraig; &dc2; &deepsyn -I 100 -T {w1_t} -S 7 -v; &fraig; &dc2", f"&fraig; &dc2; &deepsyn -I 100 -T {w1_t} -S 7 -v; &fraig; &dc2", True, w1_t + 60),
        ("w1_17_gia_rrr2_X2", "GIA+RRR2", f"&fraig; &dc2; &rrr2 -X 2 -M -1 -T {w1_t}; &dc2", f"&fraig; &dc2; &rrr2 -X 2 -M -1 -T {w1_t}; &dc2", True, w1_t + 60),
        ("w1_18_gia_rrr2_X5_Y2", "GIA+RRR2", f"&fraig; &dc2; &rrr2 -X 5 -Y 2 -M -1 -e -T {w1_t}; &dc2", f"&fraig; &dc2; &rrr2 -X 5 -Y 2 -M -1 -e -T {w1_t}; &dc2", True, w1_t + 60),
    ]

    print(f"\n=== Wave 1: launching {len(wave1_jobs)} ABC recipes in parallel (workers={args.workers}) ===", flush=True)
    wave1_results: List[Dict[str, object]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [
            ex.submit(run_job, abc, orig_aig, orig_aig, outdir / "wave1", *job)
            for job in wave1_jobs
        ]
        for fut in concurrent.futures.as_completed(futs):
            r = fut.result()
            wave1_results.append(r)
            pct = f"{100.0 * (orig_and - r['and']) / orig_and:.2f}%" if r["and"] is not None else "N/A"
            print(
                f"  [{r['name']:22s}] {r['status']:8s} and={str(r['and']):>6s} ({pct:>6s}) "
                f"lev={str(r['lev']):>3s} wall={r['wall_s']:6.2f}s cec={r['cec']} ({r['cec_s']}s)",
                flush=True,
            )

    valid_w1 = [r for r in wave1_results if r["ok"]]
    valid_w1.sort(key=lambda r: (int(r["and"]), int(r["lev"])))
    if not valid_w1:
        print("ERROR: No valid Wave 1 result!", file=sys.stderr)
        return 1
    w1_best = valid_w1[0]
    w1_best_aig = Path(str(w1_best["aig"]))
    print(f"\n[Wave 1 Winner] {w1_best['name']}: and={w1_best['and']} lev={w1_best['lev']} (elapsed={time.monotonic()-t_global:.1f}s)", flush=True)

    # Wave 2: Parallel endgame polish starting from Wave 1 Winner (plus 2nd-best if distinct family)
    w2_t = args.wave2_time
    wave2_jobs = [
        ("w2_01_deepsyn_s1", "Endgame", f"W1_best -> &deepsyn -I 200 -T {w2_t} -S 1 -v; &fraig; &dc2", f"&deepsyn -I 200 -T {w2_t} -S 1 -v; &fraig; &dc2", True, w2_t + 60),
        ("w2_02_deepsyn_s7", "Endgame", f"W1_best -> &deepsyn -I 200 -T {w2_t} -S 7 -v; &fraig; &dc2", f"&deepsyn -I 200 -T {w2_t} -S 7 -v; &fraig; &dc2", True, w2_t + 60),
        ("w2_03_rrr2_X5_Y2", "Endgame", f"W1_best -> &rrr2 -X 5 -Y 2 -M -1 -e -T {w2_t}; &dc2; &put; resyn2rs; dc2; &get; &fraig", f"&rrr2 -X 5 -Y 2 -M -1 -e -T {w2_t}; &dc2; &put; {RESYN2RS}; dc2; &get; &fraig", True, w2_t + 60),
        ("w2_04_rrr2_X2_Y1", "Endgame", f"W1_best -> &rrr2 -X 2 -Y 1 -M -1 -e -T {w2_t}; &dc2; &put; resyn2rs; dc2; &get; &fraig", f"&rrr2 -X 2 -Y 1 -M -1 -e -T {w2_t}; &dc2; &put; {RESYN2RS}; dc2; &get; &fraig", True, w2_t + 60),
        ("w2_05_mfs2_deep_loop", "Endgame", "W1_best -> (if -K 6 -a; mfs2 -W 5 -M 1000 -L 200; strash; fraig; resyn2rs; dc2; if -K 4 -a; mfs2 -W 5 -M 1000 -L 200; strash; resyn2rs; dc2)x2", f"if -K 6 -a; mfs2 -W 5 -M 1000 -L 200; strash; fraig; {RESYN2RS}; dc2; if -K 4 -a; mfs2 -W 5 -M 1000 -L 200; strash; {RESYN2RS}; dc2; if -K 6 -a; mfs2 -W 5 -M 1000 -L 200; strash; fraig; {RESYN2RS}; dc2; if -K 4 -a; mfs2 -W 5 -M 1000 -L 200; strash; {RESYN2RS}; dc2", False, w2_t + 90),
        ("w2_06_hybrid_chain", "Endgame", f"W1_best -> mfs2(K6)+resyn2rs+dc2 -> &rrr2({w2_t//2}s) -> &deepsyn({w2_t//2}s) -> &fraig; &dc2", f"&put; if -K 6 -a; mfs2 -W 4 -M 600 -L 200; strash; fraig; {RESYN2RS}; dc2; &get; &rrr2 -X 5 -Y 2 -M -1 -e -T {w2_t//2}; &dc2; &deepsyn -I 100 -T {w2_t//2} -S 3 -v; &fraig; &dc2", True, w2_t + 90),
    ]

    print(f"\n=== Wave 2: polishing Wave 1 winner ({w1_best['name']}={w1_best['and']}) with {len(wave2_jobs)} combos in parallel ===", flush=True)
    wave2_results: List[Dict[str, object]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(args.workers, len(wave2_jobs))) as ex:
        futs = [
            ex.submit(run_job, abc, orig_aig, w1_best_aig, outdir / "wave2", *job)
            for job in wave2_jobs
        ]
        for fut in concurrent.futures.as_completed(futs):
            r = fut.result()
            wave2_results.append(r)
            pct = f"{100.0 * (orig_and - r['and']) / orig_and:.2f}%" if r["and"] is not None else "N/A"
            print(
                f"  [{r['name']:22s}] {r['status']:8s} and={str(r['and']):>6s} ({pct:>6s}) "
                f"lev={str(r['lev']):>3s} wall={r['wall_s']:6.2f}s cec={r['cec']} ({r['cec_s']}s)",
                flush=True,
            )

    all_results = wave1_results + wave2_results
    valid_all = [r for r in all_results if r["ok"]]
    valid_all.sort(key=lambda r: (int(r["and"]), int(r["lev"])))
    champ = valid_all[0]
    champ_aig = outdir / "b17_abc_best.aig"
    champ_aag = outdir / "b17_abc_best.aag"
    shutil.copy2(Path(str(champ["aig"])), champ_aig)
    aag_hdr = aig_to_aag(champ_aig, champ_aag)
    # Independent ABC verification of the ASCII .aag file itself!
    eq_aag, cec_aag_s = verify_cec(abc, orig_aig, champ_aag)

    # Also check how many native gates champ_aig maps to with unit_area_5in.genlib
    mapped_gates = None
    if args.genlib and Path(args.genlib).is_file():
        map_proc = subprocess.run(
            [str(abc), "-c", f"read_genlib {Path(args.genlib).resolve()}; read_aiger {champ_aig}; dch; map -a; print_stats; quit"],
            capture_output=True,
            text=True,
            timeout=120,
        )
        m = re.search(r"\bnd\s*=\s*(\d+)", map_proc.stdout + "\n" + map_proc.stderr)
        if m:
            mapped_gates = int(m.group(1))

    total_wall = time.monotonic() - t_global
    print(
        f"\n[CHAMPION] {champ['name']}: orig_and={orig_and} -> best_and={champ['and']} "
        f"(saved={orig_and - int(champ['and'])}, -{100.0*(orig_and - int(champ['and']))/orig_and:.2f}%) "
        f"lev={champ['lev']} aag_cec={'equivalent' if eq_aag else 'FAILED'} ({cec_aag_s:.2f}s) "
        f"mapped_native_gates={mapped_gates} total_wall={total_wall:.1f}s",
        flush=True,
    )

    # Write summary.tsv and results.json
    tsv_path = outdir / "summary.tsv"
    fieldnames = ["name", "family", "status", "and", "saved", "red_pct", "lev", "wall_s", "cec", "cec_s", "desc", "aig"]
    with tsv_path.open("w", encoding="utf-8", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fieldnames, delimiter="\t")
        w.writeheader()
        for r in sorted(all_results, key=lambda x: (0 if x["ok"] else 1, x["and"] if x["and"] is not None else 10**9)):
            saved = (orig_and - int(r["and"])) if r["and"] is not None else ""
            pct = f"{100.0 * (orig_and - int(r['and'])) / orig_and:.2f}" if r["and"] is not None else ""
            w.writerow({**{k: r.get(k, "") for k in fieldnames}, "saved": saved, "red_pct": pct})

    (outdir / "results.json").write_text(
        json.dumps(
            {
                "input": str(inp),
                "orig_and": orig_and,
                "orig_lev": orig_lev,
                "champion": champ,
                "champ_aig": str(champ_aig),
                "champ_aag": str(champ_aag),
                "aag_header": aag_hdr,
                "aag_cec_equivalent": eq_aag,
                "aag_cec_s": round(cec_aag_s, 2),
                "champ_mapped_native_gates_est": mapped_gates,
                "total_wall_s": round(total_wall, 2),
                "results": all_results,
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    return 0 if eq_aag else 2


if __name__ == "__main__":
    raise SystemExit(main())
