#!/usr/bin/env python3
"""Reproducible sequential benchmark runner for satrar_v2 rar_optimize.

Runs standard b17 (or custom BENCH) smoke and comparison suites sequentially on a
single host, verifying each final published BENCH on disk and recording full
provenance, stepwise CEC verdicts, checkpoint timelines, and phase timings.
"""

from __future__ import annotations

import argparse
import csv
import dataclasses
import datetime as dt
import hashlib
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple


@dataclasses.dataclass(frozen=True)
class RunConfig:
    name: str
    limit_seconds: float
    alternatives: str = "both"
    policy: str = "lookahead2"
    gate_search: str = "tiered"
    batch1: int = 30
    batch2: int = 16
    width: int = 3
    cec_shortlist: int = 4
    rank_alternatives: bool = True
    projection_cache: bool = True
    zero_lookahead: bool = True


def repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_capture(cmd: List[str], cwd: Path, env: Optional[Dict[str, str]] = None, stdin_text: Optional[str] = None) -> Tuple[int, str, str]:
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        input=stdin_text,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return proc.returncode, proc.stdout, proc.stderr


def detect_binary(root: Path, explicit: Optional[str]) -> Path:
    if explicit:
        candidate = Path(explicit).expanduser().resolve()
        if not candidate.is_file():
            raise FileNotFoundError(f"satrar_v2 binary not found: {candidate}")
        return candidate
    v2 = root / "satrar-circuit-v2"
    candidates = [
        v2 / "build-macos" / "satrar_v2",
        v2 / "build-msvc" / "release-ninja" / "satrar_v2.exe",
        v2 / "build-msvc" / "Release" / "satrar_v2.exe",
        v2 / "build" / "satrar_v2",
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise FileNotFoundError("Could not locate satrar_v2 executable; pass --binary explicitly.")


def detect_abc(root: Path, explicit: Optional[str]) -> Tuple[Optional[Path], str]:
    chosen: Optional[Path] = None
    if explicit:
        chosen = Path(explicit).expanduser().resolve()
    elif os.environ.get("SATRAR_ABC_EXE"):
        chosen = Path(os.environ["SATRAR_ABC_EXE"]).expanduser().resolve()
    else:
        for name in ("yosys-abc", "abc"):
            found = shutil.which(name)
            if found:
                chosen = Path(found).resolve()
                break
        if chosen is None:
            win_abc = root / "satrar-cpp" / "tools" / "abc" / "bin" / "yosys-abc.exe"
            if win_abc.is_file():
                chosen = win_abc.resolve()

    if chosen is None or not chosen.is_file():
        return chosen, "unavailable"

    version_parts: List[str] = []
    yosys_bin = shutil.which("yosys")
    if yosys_bin:
        rc, out, err = run_capture([yosys_bin, "-V"], cwd=root)
        if rc == 0 and out.strip():
            version_parts.append(out.strip().splitlines()[0])
    rc, out, err = run_capture([str(chosen), "-c", "quit"], cwd=root)
    banner = (out + "\n" + err).strip().splitlines()
    if banner:
        version_parts.append(banner[0])
    return chosen, " | ".join(version_parts) if version_parts else str(chosen)


def detect_git_info(root: Path) -> Dict[str, object]:
    rc_sha, sha, _ = run_capture(["git", "rev-parse", "HEAD"], cwd=root)
    rc_br, br, _ = run_capture(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd=root)
    rc_st, st, _ = run_capture(["git", "status", "--porcelain"], cwd=root)
    dirty_tracked = any(line and not line.startswith("??") for line in st.splitlines()) if rc_st == 0 else None
    return {
        "commit": sha.strip() if rc_sha == 0 else "unknown",
        "branch": br.strip() if rc_br == 0 else "unknown",
        "dirty_tracked": dirty_tracked,
    }


def detect_toolchain(root: Path) -> str:
    for tool in ("clang++", "g++", "cl"):
        found = shutil.which(tool)
        if not found:
            continue
        flag = "--version" if tool != "cl" else ""
        cmd = [found, flag] if flag else [found]
        rc, out, err = run_capture(cmd, cwd=root)
        text = (out or err).strip().splitlines()
        if text:
            return text[0]
    return "unknown"


def read_bench_stats(binary: Path, bench_path: Path, cwd: Path, env: Dict[str, str]) -> Dict[str, int]:
    script = f'read "{bench_path}"\nquit\n'
    rc, out, err = run_capture([str(binary)], cwd=cwd, env=env, stdin_text=script)
    if rc != 0:
        raise RuntimeError(f"Failed to read {bench_path} via {binary}: {err.strip()}")
    stats: Dict[str, int] = {"pi": -1, "po": -1, "gates": -1, "wires": -1, "dff": 0}
    for line in out.splitlines():
        m = re.match(r"read pi=(\d+) po=(\d+) gates=(\d+) wires=(\d+)", line.strip())
        if m:
            stats["pi"] = int(m.group(1))
            stats["po"] = int(m.group(2))
            stats["gates"] = int(m.group(3))
            stats["wires"] = int(m.group(4))
        elif line.strip().startswith("gates "):
            m_dff = re.search(r"\bdff=(\d+)", line)
            if m_dff:
                stats["dff"] = int(m_dff.group(1))
    return stats


def parse_kv(line: str) -> Dict[str, str]:
    result: Dict[str, str] = {}
    for token in line.strip().split()[1:]:
        if "=" in token:
            k, v = token.split("=", 1)
            result[k] = v
    return result


def build_suite(suite: str, include_focused: bool) -> List[RunConfig]:
    if suite == "b01-dryrun":
        return [
            RunConfig("dryrun_off", limit_seconds=5, zero_lookahead=False),
            RunConfig("dryrun_on", limit_seconds=5, zero_lookahead=True),
        ]
    configs: List[RunConfig] = []
    if suite in ("smoke", "full"):
        configs.extend(
            [
                RunConfig("smoke_off", limit_seconds=30, zero_lookahead=False),
                RunConfig("smoke_on", limit_seconds=30, zero_lookahead=True),
            ]
        )
    if suite in ("standard", "full"):
        configs.extend(
            [
                RunConfig("standard_off", limit_seconds=60, zero_lookahead=False),
                RunConfig("standard_on", limit_seconds=60, zero_lookahead=True),
            ]
        )
    if include_focused:
        configs.extend(
            [
                RunConfig(
                    "focused_off",
                    limit_seconds=40,
                    gate_search="shallow-only",
                    batch1=4,
                    batch2=24,
                    width=1,
                    zero_lookahead=False,
                ),
                RunConfig(
                    "focused_on",
                    limit_seconds=40,
                    gate_search="shallow-only",
                    batch1=4,
                    batch2=24,
                    width=1,
                    zero_lookahead=True,
                ),
            ]
        )
    return configs


def build_command(binary: Path, input_path: Path, output_path: Path, cfg: RunConfig, seed: int) -> List[str]:
    cmd = [
        str(binary),
        "rar_optimize",
        "--input",
        str(input_path),
        "--output",
        str(output_path),
        "--alternatives",
        cfg.alternatives,
        "--policy",
        cfg.policy,
        "--gate-search",
        cfg.gate_search,
        "--limit-seconds",
        f"{cfg.limit_seconds:g}",
        "--batch1",
        str(cfg.batch1),
        "--batch2",
        str(cfg.batch2),
        "--width",
        str(cfg.width),
        "--cec-shortlist",
        str(cfg.cec_shortlist),
        "--seed",
        str(seed),
    ]
    if cfg.rank_alternatives:
        cmd.append("--rank-alternatives")
    if not cfg.projection_cache:
        cmd.append("--no-projection-cache")
    if not cfg.zero_lookahead:
        cmd.append("--no-zero-lookahead")
    return cmd


def extract_zero_gain_paths(rounds_tsv: Path, run_id: str, seed: int) -> List[Dict[str, str]]:
    if not rounds_tsv.is_file():
        return []
    rows: List[Dict[str, str]] = []
    with rounds_tsv.open("r", encoding="utf-8", newline="") as handle:
        reader = csv.DictReader(handle, delimiter="\t")
        by_round: Dict[str, List[Dict[str, str]]] = {}
        for row in reader:
            by_round.setdefault(row["round"], []).append(row)
        for rnd in sorted(by_round, key=lambda x: int(x)):
            group = by_round[rnd]
            if len(group) >= 2 and group[0].get("hop") == "1" and int(group[0].get("gain", "1")) == 0:
                for item in group:
                    entry = {"run": run_id, "seed": str(seed)}
                    entry.update(item)
                    rows.append(entry)
    return rows


def format_float(value: object, digits: int = 4) -> str:
    try:
        return f"{float(value):.{digits}f}"
    except (TypeError, ValueError):
        return ""


def write_tsv(path: Path, fieldnames: List[str], rows: List[Dict[str, object]]) -> None:
    with path.open("w", encoding="utf-8", newline="") as handle:
        writer = csv.DictWriter(
            handle,
            fieldnames=fieldnames,
            delimiter="\t",
            extrasaction="ignore",
            lineterminator="\n",
        )
        writer.writeheader()
        for row in rows:
            writer.writerow(row)


def write_markdown_summary(
    path: Path,
    manifest: Dict[str, object],
    summary_rows: List[Dict[str, object]],
) -> None:
    lines: List[str] = []
    lines.append(f"# SatRAR Benchmark Summary ({manifest['suite']})")
    lines.append("")
    lines.append("## Environment & Provenance")
    lines.append(f"- **Host**: `{manifest['host_os']}` (`{manifest['host_arch']}`, `{manifest['host_name']}`, CPUs: `{manifest['cpu_count']}`)")
    lines.append(f"- **Git**: `{manifest['git']['branch']}` @ `{manifest['git']['commit']}` (tracked dirty: `{manifest['git']['dirty_tracked']}`)")
    lines.append(f"- **Toolchain**: `{manifest['toolchain']}`")
    lines.append(f"- **ABC**: `{manifest['abc_path']}` (`{manifest['abc_version']}`)")
    lines.append(
        f"- **Input**: `{manifest['input_path']}` (SHA-256: `{manifest['input_sha256']}`, "
        f"native gates: `{manifest['input_gates']}`, DFF: `{manifest['input_dff']}`)"
    )
    lines.append(f"- **Seeds**: `{manifest['seeds']}` (executed sequentially on one host)")
    lines.append("")
    lines.append("## Per-Run Results")
    lines.append("")
    lines.append(
        "| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Queries | Queries/s | "
        "Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |"
    )
    lines.append("|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|")
    for r in summary_rows:
        lines.append(
            f"| {r['config']} | {r['seed']} | {r['limit_s']} | {r['wall_s']} | {r['status']} | "
            f"{r['gates_before']} -> {r['gates_after']} | {r['saved']} | {r['commits']} | {r['queries']} | "
            f"{r['queries_per_s']} | {r['search_s']} | {r['projection_s']} | {r['lookahead_s']} | "
            f"{r['revision_rebuild_s']} | {r['serialize_s']} | {r['cec_s']} | {r['disk_verify']} |"
        )

    lines.append("")
    lines.append("## Per-Configuration Aggregates")
    lines.append("")
    lines.append(
        "| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Mean Queries/s | "
        "Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |"
    )
    lines.append("|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|")
    grouped: Dict[str, List[Dict[str, object]]] = {}
    for r in summary_rows:
        grouped.setdefault(str(r["config"]), []).append(r)
    for cfg_name, group in grouped.items():
        saved_vals = [int(x["saved"]) for x in group]
        qps_vals = [float(x["queries_per_s"]) for x in group]
        search_vals = [float(x["search_s"]) for x in group]
        proj_vals = [float(x["projection_s"]) for x in group]
        look_vals = [float(x["lookahead_s"]) for x in group]
        cec_vals = [float(x["cec_s"]) for x in group]
        ser_vals = [float(x["serialize_s"]) for x in group]
        lines.append(
            f"| {cfg_name} | {group[0]['limit_s']} | {len(group)} | {statistics.mean(saved_vals):.2f} | "
            f"{min(saved_vals)} / {max(saved_vals)} | {statistics.mean(qps_vals):.2f} | "
            f"{statistics.mean(search_vals):.2f} | {statistics.mean(proj_vals):.2f} | "
            f"{statistics.mean(look_vals):.2f} | {statistics.mean(cec_vals):.2f} | "
            f"{statistics.mean(ser_vals):.2f} |"
        )
    lines.append("")
    path.write_text("\n".join(lines), encoding="utf-8", newline="\n")


def main() -> int:
    parser = argparse.ArgumentParser(description="Run reproducible sequential satrar_v2 benchmarks.")
    parser.add_argument(
        "--suite",
        choices=("smoke", "standard", "full", "b01-dryrun"),
        default="full",
        help="Benchmark suite to run (default: full = 30s smoke + 60s standard).",
    )
    parser.add_argument(
        "--include-focused",
        action="store_true",
        help="Also include the 40s shallow-only focused comparison pair.",
    )
    parser.add_argument(
        "--seeds",
        default="1,2,3",
        help="Comma-separated seed list (default: 1,2,3).",
    )
    parser.add_argument("--input", default=None, help="Input BENCH path (defaults to b17.bench, or b01.bench for b01-dryrun).")
    parser.add_argument("--binary", default=None, help="Path to satrar_v2 executable.")
    parser.add_argument("--abc", default=None, help="Path to ABC executable (overrides SATRAR_ABC_EXE).")
    parser.add_argument("--outdir", default=None, help="Output directory for artifacts and summary TSVs.")
    args = parser.parse_args()

    root = repo_root()
    binary = detect_binary(root, args.binary)
    abc_path, abc_version = detect_abc(root, args.abc)
    seeds = [int(item.strip()) for item in args.seeds.split(",") if item.strip()]
    if not seeds:
        raise ValueError("At least one seed is required.")

    if args.input:
        input_path = Path(args.input).expanduser().resolve()
    elif args.suite == "b01-dryrun":
        input_path = (root / "satrar-cpp" / "benchmarks" / "inputs" / "itc99" / "b01.bench").resolve()
    else:
        input_path = (root / "satrar-cpp" / "benchmarks" / "inputs" / "itc99" / "b17.bench").resolve()
    if not input_path.is_file():
        raise FileNotFoundError(f"Input BENCH not found: {input_path}")

    env = os.environ.copy()
    if abc_path is not None:
        env["SATRAR_ABC_EXE"] = str(abc_path)

    os_tag = platform.system().lower()
    stamp = dt.datetime.now().strftime("%Y%m%d_%H%M%S")
    if args.outdir:
        outdir = Path(args.outdir).expanduser().resolve()
    else:
        outdir = root / "satrar-circuit-v2" / "results" / f"b17_benchmark_{os_tag}_{stamp}"
    outdir.mkdir(parents=True, exist_ok=True)

    input_sha = sha256_file(input_path)
    input_stats = read_bench_stats(binary, input_path, root, env)
    configs = build_suite(args.suite, args.include_focused)

    manifest: Dict[str, object] = {
        "created_at": dt.datetime.now().astimezone().isoformat(),
        "suite": args.suite,
        "include_focused": args.include_focused,
        "seeds": seeds,
        "host_os": platform.platform(),
        "host_arch": platform.machine(),
        "host_name": platform.node(),
        "cpu_count": os.cpu_count(),
        "git": detect_git_info(root),
        "toolchain": detect_toolchain(root),
        "binary": str(binary),
        "abc_path": str(abc_path) if abc_path else "unavailable",
        "abc_version": abc_version,
        "input_path": str(input_path),
        "input_sha256": input_sha,
        "input_gates": input_stats["gates"],
        "input_dff": input_stats["dff"],
        "input_pi": input_stats["pi"],
        "input_po": input_stats["po"],
        "runs": [],
    }

    summary_rows: List[Dict[str, object]] = []
    checkpoint_rows: List[Dict[str, object]] = []
    step_cec_rows: List[Dict[str, object]] = []
    zero_gain_rows: List[Dict[str, object]] = []

    total_runs = len(configs) * len(seeds)
    run_index = 0
    for cfg in configs:
        for seed in seeds:
            run_index += 1
            run_id = f"{cfg.name}_s{seed}"
            bench_out = outdir / f"{run_id}.bench"
            log_out = outdir / f"{run_id}.log"
            cmd = build_command(binary, input_path, bench_out, cfg, seed)
            manifest["runs"].append({"run_id": run_id, "config": cfg.name, "seed": seed, "command": cmd})

            print(
                f"[{run_index}/{total_runs}] running {run_id} (limit={cfg.limit_seconds:g}s, "
                f"zero_lookahead={cfg.zero_lookahead})...",
                flush=True,
            )
            t0 = time.monotonic()
            rc, stdout, stderr = run_capture(cmd, cwd=root, env=env)
            wall_s = time.monotonic() - t0
            log_out.write_text(f"$ {' '.join(cmd)}\n\n--- STDOUT ---\n{stdout}\n--- STDERR ---\n{stderr}", encoding="utf-8")

            opt_kv: Dict[str, str] = {}
            profile_kv: Dict[str, str] = {}
            first_improvement_s: Optional[float] = None
            last_checkpoint_s: Optional[float] = None
            published_checkpoints = 0
            step_cec_total = 0
            step_cec_ok = 0
            step_cec_fail = 0

            for line in (stdout + "\n" + stderr).splitlines():
                stripped = line.strip()
                if stripped.startswith("rar_optimize "):
                    opt_kv = parse_kv(stripped)
                elif stripped.startswith("profile "):
                    profile_kv = parse_kv(stripped)
                elif stripped.startswith("checkpoint "):
                    ck = parse_kv(stripped)
                    gate_count = int(ck.get("gate_count", "-1"))
                    published = ck.get("published") == "1"
                    elapsed_s = float(ck.get("elapsed_s", "0"))
                    checkpoint_rows.append(
                        {
                            "run": run_id,
                            "config": cfg.name,
                            "seed": seed,
                            "limit_s": f"{cfg.limit_seconds:g}",
                            "gate_count": gate_count,
                            "cec": ck.get("cec", ""),
                            "published": int(published),
                            "elapsed_s": f"{elapsed_s:.6f}",
                        }
                    )
                    if published:
                        published_checkpoints += 1
                        last_checkpoint_s = elapsed_s
                        if gate_count < input_stats["gates"] and first_improvement_s is None:
                            first_improvement_s = elapsed_s
                elif stripped.startswith("cec "):
                    ck = parse_kv(stripped)
                    add_v = ck.get("addition", "")
                    rem_v = ck.get("removal", "")
                    step_cec_total += 1
                    if add_v == "equivalent" and rem_v == "equivalent":
                        step_cec_ok += 1
                    else:
                        step_cec_fail += 1
                    step_cec_rows.append(
                        {
                            "run": run_id,
                            "config": cfg.name,
                            "seed": seed,
                            "key": ck.get("key", ""),
                            "addition_cec": add_v,
                            "removal_cec": rem_v,
                        }
                    )

            gates_before = int(opt_kv.get("gates_before", str(input_stats["gates"])))
            gates_after = int(opt_kv.get("gates_after", str(gates_before)))
            saved = gates_before - gates_after
            commits = int(opt_kv.get("commits", "0"))
            rounds = int(opt_kv.get("rounds", "0"))
            cec_pairs = int(opt_kv.get("cec_pairs", "0"))
            status = opt_kv.get("status", f"ExitCode{rc}")

            reloaded_gates = -1
            reloaded_dff = -1
            output_sha = ""
            disk_verify = "missing"
            if bench_out.is_file():
                output_sha = sha256_file(bench_out)
                reloaded = read_bench_stats(binary, bench_out, root, env)
                reloaded_gates = reloaded["gates"]
                reloaded_dff = reloaded["dff"]
                if (
                    rc == 0
                    and reloaded_gates == gates_after
                    and reloaded_dff == input_stats["dff"]
                    and reloaded["pi"] == input_stats["pi"]
                    and reloaded["po"] == input_stats["po"]
                ):
                    disk_verify = "ok"
                else:
                    disk_verify = "mismatch"

            queries = int(profile_kv.get("queries", "0"))
            queries_per_s = queries / wall_s if wall_s > 0 else 0.0

            zero_paths = extract_zero_gain_paths(Path(str(bench_out) + ".rounds.tsv"), run_id, seed)
            zero_gain_rows.extend(zero_paths)

            row: Dict[str, object] = {
                "run": run_id,
                "config": cfg.name,
                "seed": seed,
                "limit_s": f"{cfg.limit_seconds:g}",
                "wall_s": f"{wall_s:.3f}",
                "exit_code": rc,
                "status": status,
                "alternatives": cfg.alternatives,
                "policy": cfg.policy,
                "gate_search": cfg.gate_search,
                "batch1": cfg.batch1,
                "batch2": cfg.batch2,
                "width": cfg.width,
                "cec_shortlist": cfg.cec_shortlist,
                "zero_reserved": cfg.zero_lookahead,
                "gates_before": gates_before,
                "gates_after": gates_after,
                "saved": saved,
                "reloaded_gates": reloaded_gates,
                "dff": reloaded_dff,
                "disk_verify": disk_verify,
                "commits": commits,
                "rounds": rounds,
                "cec_pairs": cec_pairs,
                "step_cec_total": step_cec_total,
                "step_cec_ok": step_cec_ok,
                "step_cec_fail": step_cec_fail,
                "published_checkpoints": published_checkpoints,
                "first_improvement_s": format_float(first_improvement_s, 4) if first_improvement_s is not None else "",
                "last_checkpoint_s": format_float(last_checkpoint_s, 4) if last_checkpoint_s is not None else "",
                "queries": queries,
                "queries_per_s": f"{queries_per_s:.2f}",
                "wire_previews": profile_kv.get("wire_previews", "0"),
                "gate_previews": profile_kv.get("gate_previews", "0"),
                "schedule_s": format_float(profile_kv.get("schedule_s", 0)),
                "search_s": format_float(profile_kv.get("search_s", 0)),
                "preview_s": format_float(profile_kv.get("preview_s", 0)),
                "lookahead_s": format_float(profile_kv.get("lookahead_s", 0)),
                "revision_rebuild_s": format_float(profile_kv.get("revision_rebuild_s", 0)),
                "revision_rebuilds": profile_kv.get("revision_rebuilds", "0"),
                "projection_s": format_float(profile_kv.get("projection_s", 0)),
                "setup_s": format_float(profile_kv.get("setup_s", 0)),
                "projection_builds": profile_kv.get("projection_builds", "0"),
                "projection_cache_hits": profile_kv.get("projection_cache_hits", "0"),
                "shallow_s": format_float(profile_kv.get("shallow_s", 0)),
                "deep_s": format_float(profile_kv.get("deep_s", 0)),
                "shallow_trials": profile_kv.get("shallow_trials", "0"),
                "deep_trials": profile_kv.get("deep_trials", "0"),
                "serialize_s": format_float(profile_kv.get("serialize_s", 0)),
                "checkpoint_s": format_float(profile_kv.get("checkpoint_s", 0)),
                "checkpoint_cec_s": format_float(profile_kv.get("checkpoint_cec_s", 0)),
                "move_cec_s": format_float(profile_kv.get("move_cec_s", 0)),
                "cec_s": format_float(profile_kv.get("cec_s", 0)),
                "zero_gain_reserved": profile_kv.get("zero_gain_reserved", "0"),
                "zero_gain_committed": profile_kv.get("zero_gain_committed", "0"),
                "input_sha256": input_sha,
                "output_sha256": output_sha,
                "output_path": str(bench_out),
            }
            summary_rows.append(row)
            print(
                f"    -> {status} gates={gates_before}->{gates_after} (saved={saved}) "
                f"commits={commits} q/s={queries_per_s:.2f} cec_s={row['cec_s']} disk={disk_verify}",
                flush=True,
            )

    summary_fields = list(summary_rows[0].keys()) if summary_rows else []
    write_tsv(outdir / "summary.tsv", summary_fields, summary_rows)
    write_tsv(
        outdir / "checkpoints.tsv",
        ["run", "config", "seed", "limit_s", "gate_count", "cec", "published", "elapsed_s"],
        checkpoint_rows,
    )
    write_tsv(
        outdir / "step_cec.tsv",
        ["run", "config", "seed", "key", "addition_cec", "removal_cec"],
        step_cec_rows,
    )
    if zero_gain_rows:
        zg_fields = list(zero_gain_rows[0].keys())
        write_tsv(outdir / "zero_gain_paths.tsv", zg_fields, zero_gain_rows)
    else:
        write_tsv(
            outdir / "zero_gain_paths.tsv",
            [
                "run", "seed", "round", "policy", "hop", "target_gate", "pin", "polarity",
                "alt_kind", "attachment", "alt_sources", "gain", "path_gain", "deleted_gates",
                "key", "addition_cec", "removal_cec", "stage",
            ],
            [],
        )

    (outdir / "run_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    write_markdown_summary(outdir / "summary.md", manifest, summary_rows)
    print(f"Benchmark complete. Summary written to: {outdir / 'summary.tsv'}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
