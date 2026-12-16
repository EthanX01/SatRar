#!/usr/bin/env python3
"""Stage 9 Controlled Benchmark & Continuation Suite (Sequential Execution, 100% Official ABC &cec).

Runs:
  Part 1 (b17 5m Controlled A/B from ABC Extreme 19,701):
    - Stage 9 Topo-Window (`topo_window_only`, 300s)
    - Stage 9 SAT-Guided Window (`sat_window_only`, 300s)
    - Stage 9 Full (`full`, 300s)
    (Directly comparable to Stage 8J 5m 3-seed mean 19,279.3 +/- 32.6!)
  Part 2 (b18 8m From-Scratch Scaling Fix Verification from ABC Extreme 55,479):
    - Stage 9 Full (`full`, 480s) -> proves Adaptive SatRAR + Window LNS fixes >50k scaling vs Stage 8J & Pure ABC!
  Part 3 (All-Time Continuation from Stage 8I: b17=18,589, b18=51,121, b19=102,272):
    - b17 (240s), b18 (300s), b19 (360s)
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
STAGE9_SCRIPT = ROOT / "satrar-circuit-v2/scripts/stage9_evolve.py"
OUT_ROOT = ROOT / "satrar-circuit-v2/results/stage9_benchmark_20261216"


def run_job(tag: str, circuit: str, start_mode: str, ablation_mode: str, budget_s: int, seed: int) -> dict:
    job_dir = OUT_ROOT / tag
    cmd = [
        sys.executable, str(STAGE9_SCRIPT),
        "--circuits", circuit,
        "--start-mode", start_mode,
        "--ablation-mode", ablation_mode,
        "--budget-override", str(budget_s),
        "--seed", str(seed),
        "--out-dir", str(job_dir),
    ]
    print(f"\n>>> [SUITE] Starting {tag} ({circuit}, {start_mode}/{ablation_mode}, {budget_s}s, seed={seed}) ...", flush=True)
    t0 = time.monotonic()
    p = subprocess.run(cmd, text=True)
    dt = round(time.monotonic() - t0, 2)
    sum_file = job_dir / "summary.json"
    rec = {}
    if sum_file.is_file():
        data = json.loads(sum_file.read_text(encoding="utf-8"))
        if data.get("results"):
            rec = data["results"][0]
    rec["tag"] = tag
    rec["returncode"] = p.returncode
    rec["suite_wall_s"] = dt
    print(
        f"<<< [SUITE] Finished {tag}: {rec.get('start_and')} -> {rec.get('best_and')} "
        f"(lev={rec.get('best_lev')}, dg={rec.get('dg_and')}@{rec.get('dg_lev')}, "
        f"gens={rec.get('gens')}, cec={rec.get('final_cec_ok')}/{rec.get('dg_cec_ok')}, {dt}s)",
        flush=True,
    )
    return rec


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--parts", nargs="+", choices=["part1", "part2", "part3"], default=["part1", "part2", "part3"])
    args = ap.parse_args()

    OUT_ROOT.mkdir(parents=True, exist_ok=True)
    summary_path = OUT_ROOT / "suite_summary.json"
    results = []
    if summary_path.is_file():
        try:
            results = json.loads(summary_path.read_text(encoding="utf-8")).get("results", [])
        except Exception:
            results = []

    def record(rec: dict) -> None:
        nonlocal results
        results = [r for r in results if r.get("tag") != rec.get("tag")] + [rec]
        summary_path.write_text(json.dumps({"results": results}, indent=2), encoding="utf-8")

    if "part1" in args.parts:
        record(run_job("p1_b17_5m_topo_win", "b17", "abc_extreme", "topo_window_only", 300, 1))
        record(run_job("p1_b17_5m_sat_win",  "b17", "abc_extreme", "sat_window_only",  300, 1))
        record(run_job("p1_b17_5m_full",     "b17", "abc_extreme", "full",             300, 1))

    if "part2" in args.parts:
        record(run_job("p2_b18_8m_full",     "b18", "abc_extreme", "full",             480, 1))

    if "part3" in args.parts:
        record(run_job("p3_b17_cont_4m",     "b17", "continuation", "full",            240, 1))
        record(run_job("p3_b18_cont_5m",     "b18", "continuation", "full",            300, 1))
        record(run_job("p3_b19_cont_6m",     "b19", "continuation", "full",            360, 1))

    all_ok = all(r.get("final_cec_ok") and r.get("dg_cec_ok") and r.get("returncode") == 0 for r in results)
    print(f"\n=== STAGE 9 SUITE COMPLETE (all_cec_ok={all_ok}) -> {summary_path} ===", flush=True)
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
