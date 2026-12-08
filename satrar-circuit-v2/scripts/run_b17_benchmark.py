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
import signal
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
    adaptive_zero_lookahead: bool = False
    equal_lookahead_share: bool = False
    round_budget_seconds: float = 4.0
    checkpoint_every: int = 1
    checkpoint_interval_seconds: float = 0.0
    checkpoint_only_cec: bool = True
    multi_pass: bool = False
    compact_logs: bool = False
    causal_zero_lookahead: bool = False
    negative_lookahead_floor: int = 0
    direct_redundancy: bool = False
    absorb_dominator: bool = False
    dual_dominator_polarity: bool = False
    adaptive_batch: bool = False
    structural_tie_break: bool = False
    late_deep_search: bool = False
    backtrack_depth: int = 0
    backtrack_stall_rounds: int = 120
    max_backtracks: int = 8
    stall_seconds: float = 0.0


def repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def rel_or_abs(path: Path, root: Path) -> str:
    try:
        return path.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        return path.as_posix()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_capture(
    cmd: List[str],
    cwd: Path,
    env: Optional[Dict[str, str]] = None,
    stdin_text: Optional[str] = None,
    timeout_s: Optional[float] = None,
) -> Tuple[int, str, str, bool]:
    popen_kwargs: Dict[str, object] = {
        "cwd": str(cwd),
        "env": env,
        "stdin": subprocess.PIPE if stdin_text is not None else subprocess.DEVNULL,
        "stdout": subprocess.PIPE,
        "stderr": subprocess.PIPE,
        "text": True,
        "encoding": "utf-8",
        "errors": "replace",
    }
    if os.name != "nt":
        popen_kwargs["start_new_session"] = True
    proc = subprocess.Popen(cmd, **popen_kwargs)
    try:
        out, err = proc.communicate(input=stdin_text, timeout=timeout_s)
        return proc.returncode, out, err, False
    except subprocess.TimeoutExpired:
        if os.name != "nt":
            try:
                os.killpg(proc.pid, signal.SIGTERM)
            except OSError:
                pass
        else:
            proc.terminate()
        try:
            out, err = proc.communicate(timeout=3.0)
        except subprocess.TimeoutExpired:
            if os.name != "nt":
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except OSError:
                    pass
            else:
                proc.kill()
            out, err = proc.communicate()
        return -1, out or "", (err or "") + f"\n[runner] subprocess timed out after {timeout_s}s\n", True


def detect_binary(root: Path, explicit: Optional[str]) -> Path:
    if explicit:
        candidate = Path(explicit).expanduser().resolve()
        if not candidate.is_file():
            raise FileNotFoundError(f"satrar_v2 binary not found: {candidate}")
        return candidate
    v2 = root / "satrar-circuit-v2"
    if platform.system() == "Windows":
        candidates = [
            v2 / "build-msvc" / "release-ninja" / "satrar_v2.exe",
            v2 / "build-msvc" / "Release" / "satrar_v2.exe",
            v2 / "build" / "Release" / "satrar_v2.exe",
            v2 / "build" / "satrar_v2.exe",
        ]
    else:
        candidates = [
            v2 / "build-macos" / "satrar_v2",
            v2 / "build" / "satrar_v2",
        ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise FileNotFoundError("Could not locate satrar_v2 executable for this OS; pass --binary explicitly.")


def parse_cmake_cache(binary: Path) -> Dict[str, str]:
    info: Dict[str, str] = {}
    for parent in (binary.parent, binary.parent.parent):
        cache = parent / "CMakeCache.txt"
        if not cache.is_file():
            continue
        info["cmake_cache"] = str(cache)
        for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("#") or line.startswith("//") or "=" not in line:
                continue
            key_type, val = line.split("=", 1)
            key = key_type.split(":", 1)[0]
            if key in (
                "CMAKE_BUILD_TYPE",
                "CMAKE_CXX_COMPILER",
                "CMAKE_CXX_FLAGS_RELEASE",
                "CMAKE_GENERATOR",
                "SATRAR_ABC_EXECUTABLE",
            ):
                info[key] = val.strip()
        break
    return info


def detect_abc(root: Path, explicit: Optional[str], cmake_info: Dict[str, str]) -> Tuple[Optional[Path], str]:
    chosen: Optional[Path] = None
    if explicit:
        chosen = Path(explicit).expanduser().resolve()
    elif os.environ.get("SATRAR_ABC_EXE"):
        chosen = Path(os.environ["SATRAR_ABC_EXE"]).expanduser().resolve()
    elif cmake_info.get("SATRAR_ABC_EXECUTABLE"):
        candidate = Path(cmake_info["SATRAR_ABC_EXECUTABLE"])
        if candidate.is_file():
            chosen = candidate.resolve()

    if chosen is None:
        names = ("yosys-abc.exe", "abc.exe") if platform.system() == "Windows" else ("yosys-abc", "abc")
        for name in names:
            found = shutil.which(name)
            if found:
                chosen = Path(found).resolve()
                break
        if chosen is None and platform.system() == "Windows":
            win_abc = root / "satrar-cpp" / "tools" / "abc" / "bin" / "yosys-abc.exe"
            if win_abc.is_file():
                chosen = win_abc.resolve()

    if chosen is None or not chosen.is_file():
        return chosen, "unavailable"

    version_parts: List[str] = []
    sibling_yosys = chosen.parent / ("yosys.exe" if platform.system() == "Windows" else "yosys")
    yosys_bin = str(sibling_yosys) if sibling_yosys.is_file() else shutil.which("yosys")
    if yosys_bin and "yosys" in chosen.name.lower():
        rc, out, _, _ = run_capture([yosys_bin, "-V"], cwd=root, timeout_s=15)
        if rc == 0 and out.strip():
            version_parts.append(out.strip().splitlines()[0])

    rc, out, err, _ = run_capture([str(chosen), "-c", "version; quit"], cwd=root, timeout_s=15)
    for line in (out + "\n" + err).splitlines():
        text = line.strip()
        if not text:
            continue
        if text.startswith("========") or "ABC command line" in text:
            continue
        if "unknown command" in text.lower():
            continue
        version_parts.append(text)
        break

    return chosen, " | ".join(version_parts) if version_parts else chosen.name


def detect_git_info(root: Path) -> Dict[str, object]:
    rc_sha, sha, _, _ = run_capture(["git", "rev-parse", "HEAD"], cwd=root, timeout_s=15)
    rc_br, br, _, _ = run_capture(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd=root, timeout_s=15)
    rc_st, st, _, _ = run_capture(["git", "status", "--porcelain"], cwd=root, timeout_s=15)
    dirty_tracked = any(line and not line.startswith("??") for line in st.splitlines()) if rc_st == 0 else None
    return {
        "commit": sha.strip() if rc_sha == 0 else "unknown",
        "branch": br.strip() if rc_br == 0 else "unknown",
        "dirty_tracked": dirty_tracked,
    }


def detect_toolchain(root: Path, cmake_info: Dict[str, str]) -> Dict[str, str]:
    compiler = cmake_info.get("CMAKE_CXX_COMPILER", "")
    version = "unknown"
    probe = compiler if compiler and Path(compiler).is_file() else None
    if probe is None:
        for tool in ("clang++", "g++", "cl"):
            found = shutil.which(tool)
            if found:
                probe = found
                break
    if probe:
        is_cl = Path(probe).name.lower() in ("cl", "cl.exe")
        cmd = [probe] if is_cl else [probe, "--version"]
        _, out, err, _ = run_capture(cmd, cwd=root, timeout_s=15)
        lines = (out or err).strip().splitlines()
        if lines:
            version = lines[0]
    return {
        "compiler": compiler or (probe or "unknown"),
        "compiler_version": version,
        "build_type": cmake_info.get("CMAKE_BUILD_TYPE", "unknown"),
        "generator": cmake_info.get("CMAKE_GENERATOR", "unknown"),
        "cxx_flags_release": cmake_info.get("CMAKE_CXX_FLAGS_RELEASE", ""),
    }


def read_bench_stats(binary: Path, bench_path: Path, cwd: Path, env: Dict[str, str]) -> Dict[str, int]:
    script = f'read "{bench_path}"\nquit\n'
    rc, out, err, timed_out = run_capture([str(binary)], cwd=cwd, env=env, stdin_text=script, timeout_s=60)
    if timed_out or rc != 0:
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
    if suite == "stage3-width":
        return [
            RunConfig("w1_off", limit_seconds=60, width=1, zero_lookahead=False),
            RunConfig("w2_off", limit_seconds=60, width=2, zero_lookahead=False),
            RunConfig("w3_off", limit_seconds=60, width=3, zero_lookahead=False),
            RunConfig("w4_off", limit_seconds=60, width=4, zero_lookahead=False),
        ]
    if suite == "stage3-w1-ablation":
        return [
            RunConfig("greedy_tiered", limit_seconds=60, policy="greedy", width=1, zero_lookahead=False),
            RunConfig("w1_off_tiered", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=False),
            RunConfig("w1_off_shallow", limit_seconds=60, policy="lookahead2", gate_search="shallow-only", width=1, zero_lookahead=False),
            RunConfig("w1_adaptive_zero", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True),
            RunConfig("w1_fixed_zero", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True),
        ]
    if suite == "stage4-speedup":
        return [
            RunConfig("standard_off", limit_seconds=60, policy="lookahead2", width=3, zero_lookahead=False),
            RunConfig("w1_off_tiered", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=False),
            RunConfig("w1_off_shallow", limit_seconds=60, policy="lookahead2", gate_search="shallow-only", width=1, zero_lookahead=False),
            RunConfig("w1_adaptive_zero", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True),
        ]
    if suite == "stage5-best":
        return [
            RunConfig("w1_adaptive_zero", limit_seconds=300, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True),
            RunConfig("w1_off_shallow", limit_seconds=300, policy="lookahead2", gate_search="shallow-only", width=1, zero_lookahead=False),
        ]
    if suite == "stage5-checkpoint":
        return [
            RunConfig("ckpt_1", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=1),
            RunConfig("ckpt_20", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=20),
            RunConfig("ckpt_50", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=50),
            RunConfig("ckpt_100", limit_seconds=60, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=100),
        ]
    if suite == "stage5-negative":
        return [
            RunConfig("neg_0", limit_seconds=180, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=50, checkpoint_interval_seconds=60, multi_pass=True, compact_logs=True, negative_lookahead_floor=0),
            RunConfig("neg_m1", limit_seconds=180, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=50, checkpoint_interval_seconds=60, multi_pass=True, compact_logs=True, negative_lookahead_floor=-1),
            RunConfig("neg_m2", limit_seconds=180, policy="lookahead2", width=1, zero_lookahead=True, adaptive_zero_lookahead=True, checkpoint_every=50, checkpoint_interval_seconds=60, multi_pass=True, compact_logs=True, negative_lookahead_floor=-2),
        ]
    if suite == "stage6-full":
        return [
            RunConfig(
                "stage6_p012_bt",
                limit_seconds=7200,
                policy="lookahead2",
                width=1,
                zero_lookahead=True,
                adaptive_zero_lookahead=True,
                checkpoint_every=50,
                checkpoint_interval_seconds=60,
                multi_pass=True,
                compact_logs=True,
                negative_lookahead_floor=-1,
                direct_redundancy=True,
                absorb_dominator=True,
                dual_dominator_polarity=True,
                adaptive_batch=True,
                structural_tie_break=True,
                late_deep_search=True,
                backtrack_depth=4,
                backtrack_stall_rounds=120,
                max_backtracks=8,
                stall_seconds=600.0,
            ),
        ]
    if suite == "stage3-policy":
        return [
            RunConfig("baseline_off", limit_seconds=60, width=3, zero_lookahead=False),
            RunConfig("fixed_zero", limit_seconds=60, width=3, zero_lookahead=True),
            RunConfig("adaptive_zero", limit_seconds=60, width=3, zero_lookahead=True, adaptive_zero_lookahead=True),
            RunConfig("equal_share_off", limit_seconds=60, width=3, zero_lookahead=False, equal_lookahead_share=True),
            RunConfig("shallow_off", limit_seconds=60, width=3, gate_search="shallow-only", zero_lookahead=False),
            RunConfig("round8_off", limit_seconds=60, width=3, zero_lookahead=False, round_budget_seconds=8.0),
        ]
    if suite == "stage3-focused":
        return [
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
    if cfg.adaptive_zero_lookahead:
        cmd.append("--adaptive-zero-lookahead")
    if cfg.equal_lookahead_share:
        cmd.append("--equal-lookahead-share")
    if cfg.round_budget_seconds != 4.0:
        cmd.extend(["--round-budget-seconds", f"{cfg.round_budget_seconds:g}"])
    if cfg.checkpoint_every != 1:
        cmd.extend(["--checkpoint-every", str(cfg.checkpoint_every)])
    if cfg.checkpoint_interval_seconds > 0.0:
        cmd.extend(["--checkpoint-interval-seconds", f"{cfg.checkpoint_interval_seconds:g}"])
    if cfg.checkpoint_only_cec:
        cmd.append("--checkpoint-only-cec")
    else:
        cmd.append("--step-cec")
    if cfg.multi_pass:
        cmd.append("--multi-pass")
    if cfg.compact_logs:
        cmd.append("--compact-logs")
    if cfg.causal_zero_lookahead:
        cmd.append("--causal-zero-lookahead")
    if cfg.negative_lookahead_floor != 0:
        cmd.extend(["--negative-lookahead-floor", str(cfg.negative_lookahead_floor)])
    if cfg.direct_redundancy:
        cmd.append("--direct-redundancy")
    if cfg.absorb_dominator:
        cmd.append("--absorb-dominator")
    if cfg.dual_dominator_polarity:
        cmd.append("--dual-dominator-polarity")
    if cfg.adaptive_batch:
        cmd.append("--adaptive-batch")
    if cfg.structural_tie_break:
        cmd.append("--structural-tie-break")
    if cfg.late_deep_search:
        cmd.append("--late-deep-search")
    if cfg.backtrack_depth > 0:
        cmd.extend(["--backtrack-depth", str(cfg.backtrack_depth)])
        cmd.extend(["--backtrack-stall-rounds", str(cfg.backtrack_stall_rounds)])
        cmd.extend(["--max-backtracks", str(cfg.max_backtracks)])
    if cfg.stall_seconds > 0.0:
        cmd.extend(["--stall-seconds", f"{cfg.stall_seconds:g}"])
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
    tc = manifest["toolchain"]
    lines: List[str] = []
    lines.append(f"# SatRAR Benchmark Summary ({manifest['suite']})")
    lines.append("")
    lines.append("## Environment & Provenance")
    lines.append(
        f"- **Host**: `{manifest['host_os']}` (`{manifest['host_arch']}`, `{manifest['host_name']}`, CPUs: `{manifest['cpu_count']}`)"
    )
    lines.append(
        f"- **Git**: `{manifest['git']['branch']}` @ `{manifest['git']['commit']}` (tracked dirty: `{manifest['git']['dirty_tracked']}`)"
    )
    lines.append(
        f"- **Toolchain**: `{tc['compiler_version']}` (`build_type={tc['build_type']}`, `generator={tc['generator']}`)"
    )
    lines.append(f"- **ABC**: `{manifest['abc_path']}` (`{manifest['abc_version']}`)")
    lines.append(
        f"- **Input**: `{manifest['input_path']}` (SHA-256: `{manifest['input_sha256']}`, "
        f"native gates: `{manifest['input_gates']}`, DFF: `{manifest['input_dff']}`)"
    )
    lines.append(f"- **Seeds**: `{manifest['seeds']}` (executed sequentially on one host)")
    lines.append("")
    lines.append(
        "> **Timing note**: Phase timers overlap hierarchically and are **not** additive. "
        "`search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; "
        "`lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; "
        "`checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`."
    )
    lines.append("")
    lines.append("## Per-Run Results")
    lines.append("")
    lines.append(
        "| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | "
        "Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |"
    )
    lines.append("|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|")
    for r in summary_rows:
        lines.append(
            f"| {r['config']} | {r['seed']} | {r['limit_s']} | {r['wall_s']} | {r['status']} | "
            f"{r['gates_before']} -> {r['gates_after']} | {r['saved']} | {r['commits']} | "
            f"{r['zero_gain_reserved']}/{r['zero_gain_positive_paths']}/{r['zero_gain_committed']} | "
            f"{r['lookahead_truncated']}/{r['lookahead_children']} | {r['queries']} | "
            f"{r['queries_per_s']} | {r['search_s']} | {r['projection_s']} | {r['lookahead_s']} | "
            f"{r['revision_rebuild_s']} | {r['serialize_s']} | {r['cec_s']} | {r['disk_verify']} |"
        )

    lines.append("")
    lines.append("## Per-Configuration Aggregates")
    lines.append("")
    lines.append(
        "| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | "
        "Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |"
    )
    lines.append("|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|")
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
        z_res = sum(int(x["zero_gain_reserved"]) for x in group)
        z_com = sum(int(x["zero_gain_committed"]) for x in group)
        lines.append(
            f"| {cfg_name} | {group[0]['limit_s']} | {len(group)} | {statistics.mean(saved_vals):.2f} | "
            f"{min(saved_vals)} / {max(saved_vals)} | {z_res}/{z_com} | {statistics.mean(qps_vals):.2f} | "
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
        choices=("smoke", "standard", "full", "b01-dryrun", "stage3-width", "stage3-w1-ablation", "stage3-policy", "stage3-focused", "stage4-speedup", "stage5-best", "stage5-checkpoint", "stage5-negative", "stage6-full"),
        default="full",
        help="Benchmark suite to run (default: full = 30s smoke + 60s standard).",
    )
    parser.add_argument(
        "--configs",
        default=None,
        help="Optional comma-separated subset of config names from the selected suite.",
    )
    parser.add_argument(
        "--limit-seconds",
        type=float,
        default=None,
        help="Optional override for every config's --limit-seconds budget.",
    )
    parser.add_argument(
        "--checkpoint-every",
        type=int,
        default=None,
        help="Optional override for every config's --checkpoint-every commit count.",
    )
    parser.add_argument(
        "--checkpoint-interval-seconds",
        type=float,
        default=None,
        help="Optional override for every config's --checkpoint-interval-seconds.",
    )
    parser.add_argument(
        "--multi-pass",
        action="store_true",
        help="Enable --multi-pass queue refill for every config.",
    )
    parser.add_argument(
        "--compact-logs",
        action="store_true",
        help="Enable --compact-logs (skip .candidates.tsv / .tiers.tsv) for every config.",
    )
    parser.add_argument(
        "--causal-zero-lookahead",
        action="store_true",
        help="Enable --causal-zero-lookahead for every config.",
    )
    parser.add_argument(
        "--negative-lookahead-floor",
        type=int,
        default=None,
        help="Optional override for every config's --negative-lookahead-floor (e.g. -1 or -2).",
    )
    parser.add_argument(
        "--stall-seconds",
        type=float,
        default=None,
        help="Optional override for every config's --stall-seconds early stop.",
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
    parser.add_argument(
        "--hard-timeout-margin",
        type=float,
        default=120.0,
        help="Extra seconds beyond --limit-seconds before runner kills a hung subprocess (default: 120).",
    )
    parser.add_argument(
        "--step-cec",
        action="store_true",
        help="Require per-step addition/removal ABC &cec in addition to checkpoint CEC.",
    )
    parser.add_argument(
        "--checkpoint-only-cec",
        action="store_true",
        help="Skip per-step ABC &cec and certify only via periodic/final disk-reloaded checkpoints (default).",
    )
    parser.add_argument(
        "--allow-dirty",
        action="store_true",
        help="Allow running on a dirty git working tree (still recorded in manifest).",
    )
    args = parser.parse_args()

    root = repo_root()
    git_info = detect_git_info(root)
    if git_info["dirty_tracked"] and not args.allow_dirty and args.suite != "b01-dryrun":
        print(
            "Error: tracked files have uncommitted edits; commit first for reproducible baselines or pass --allow-dirty.",
            file=sys.stderr,
        )
        return 2

    binary = detect_binary(root, args.binary)
    cmake_info = parse_cmake_cache(binary)
    abc_path, abc_version = detect_abc(root, args.abc, cmake_info)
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
    if args.configs:
        wanted = {item.strip() for item in args.configs.split(",") if item.strip()}
        configs = [cfg for cfg in configs if cfg.name in wanted]
        if not configs:
            raise ValueError(f"No configs matched --configs={args.configs}")
    if args.limit_seconds is not None:
        if args.limit_seconds <= 0:
            raise ValueError("--limit-seconds must be positive.")
        configs = [dataclasses.replace(cfg, limit_seconds=args.limit_seconds) for cfg in configs]
    if args.checkpoint_every is not None:
        if args.checkpoint_every <= 0:
            raise ValueError("--checkpoint-every must be positive.")
        configs = [dataclasses.replace(cfg, checkpoint_every=args.checkpoint_every) for cfg in configs]
    if args.checkpoint_interval_seconds is not None:
        if args.checkpoint_interval_seconds < 0:
            raise ValueError("--checkpoint-interval-seconds must be non-negative.")
        configs = [
            dataclasses.replace(cfg, checkpoint_interval_seconds=args.checkpoint_interval_seconds)
            for cfg in configs
        ]
    if args.multi_pass:
        configs = [dataclasses.replace(cfg, multi_pass=True) for cfg in configs]
    if args.compact_logs:
        configs = [dataclasses.replace(cfg, compact_logs=True) for cfg in configs]
    if args.causal_zero_lookahead:
        configs = [dataclasses.replace(cfg, causal_zero_lookahead=True) for cfg in configs]
    if args.negative_lookahead_floor is not None:
        if args.negative_lookahead_floor > 0 or args.negative_lookahead_floor < -4:
            raise ValueError("--negative-lookahead-floor must be in [-4, 0].")
        configs = [dataclasses.replace(cfg, negative_lookahead_floor=args.negative_lookahead_floor) for cfg in configs]
    if args.stall_seconds is not None:
        if args.stall_seconds < 0:
            raise ValueError("--stall-seconds must be non-negative.")
        configs = [dataclasses.replace(cfg, stall_seconds=args.stall_seconds) for cfg in configs]
    if args.step_cec and args.checkpoint_only_cec:
        raise ValueError("Cannot pass both --step-cec and --checkpoint-only-cec.")
    if args.step_cec:
        configs = [dataclasses.replace(cfg, checkpoint_only_cec=False) for cfg in configs]
    elif args.checkpoint_only_cec:
        configs = [dataclasses.replace(cfg, checkpoint_only_cec=True) for cfg in configs]

    manifest: Dict[str, object] = {
        "created_at": dt.datetime.now().astimezone().isoformat(),
        "suite": args.suite,
        "include_focused": args.include_focused,
        "seeds": seeds,
        "host_os": platform.platform(),
        "host_arch": platform.machine(),
        "host_name": platform.node(),
        "cpu_count": os.cpu_count(),
        "git": git_info,
        "toolchain": detect_toolchain(root, cmake_info),
        "binary": rel_or_abs(binary, root),
        "abc_path": str(abc_path) if abc_path else "unavailable",
        "abc_version": abc_version,
        "input_path": rel_or_abs(input_path, root),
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
    failures: List[str] = []

    total_runs = len(configs) * len(seeds)
    run_index = 0
    for cfg in configs:
        for seed in seeds:
            run_index += 1
            run_id = f"{cfg.name}_s{seed}"
            bench_out = outdir / f"{run_id}.bench"
            log_out = outdir / f"{run_id}.log"
            cmd = build_command(binary, input_path, bench_out, cfg, seed)
            manifest["runs"].append(
                {
                    "run_id": run_id,
                    "config": cfg.name,
                    "seed": seed,
                    "command": [rel_or_abs(Path(tok), root) if Path(tok).is_absolute() and str(root) in tok else tok for tok in cmd],
                }
            )

            print(
                f"[{run_index}/{total_runs}] running {run_id} (limit={cfg.limit_seconds:g}s, "
                f"zero_lookahead={cfg.zero_lookahead})...",
                flush=True,
            )
            hard_timeout = max(cfg.limit_seconds + args.hard_timeout_margin, 60.0)
            t0 = time.monotonic()
            rc, stdout, stderr, timed_out = run_capture(cmd, cwd=root, env=env, timeout_s=hard_timeout)
            wall_s = time.monotonic() - t0
            log_out.write_text(f"$ {' '.join(cmd)}\n\n--- STDOUT ---\n{stdout}\n--- STDERR ---\n{stderr}", encoding="utf-8")

            opt_kv: Dict[str, str] = {}
            profile_kv: Dict[str, str] = {}
            first_improvement_s: Optional[float] = None
            last_checkpoint_s: Optional[float] = None
            published_checkpoints = 0
            step_cec_total = 0
            step_cec_ok = 0
            step_cec_timeout = 0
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
                    elif add_v in ("equivalent", "timeout") and rem_v in ("equivalent", "timeout"):
                        step_cec_timeout += 1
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

            has_summary = bool(opt_kv)
            gates_before = int(opt_kv.get("gates_before", str(input_stats["gates"])))
            gates_after = int(opt_kv["gates_after"]) if "gates_after" in opt_kv else -1
            saved = (gates_before - gates_after) if gates_after >= 0 else 0
            commits = int(opt_kv.get("commits", "0"))
            rounds = int(opt_kv.get("rounds", "0"))
            cec_pairs = int(opt_kv.get("cec_pairs", "0"))
            status = "RunnerTimeout" if timed_out else opt_kv.get("status", f"ExitCode{rc}")

            reloaded_gates = -1
            reloaded_dff = -1
            output_sha = ""
            disk_verify = "timeout" if timed_out else "missing"
            if not timed_out and bench_out.is_file():
                output_sha = sha256_file(bench_out)
                reloaded = read_bench_stats(binary, bench_out, root, env)
                reloaded_gates = reloaded["gates"]
                reloaded_dff = reloaded["dff"]
                if (
                    rc == 0
                    and has_summary
                    and reloaded_gates == gates_after
                    and reloaded_dff == input_stats["dff"]
                    and reloaded["pi"] == input_stats["pi"]
                    and reloaded["po"] == input_stats["po"]
                ):
                    disk_verify = "ok"
                else:
                    disk_verify = "mismatch"

            if timed_out or rc != 0 or not has_summary or disk_verify != "ok" or step_cec_fail > 0 or status == "NoCertifiedResult":
                failures.append(
                    f"{run_id}: status={status} rc={rc} disk={disk_verify} step_cec_fail={step_cec_fail}"
                )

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
                "adaptive_zero": cfg.adaptive_zero_lookahead,
                "equal_share": cfg.equal_lookahead_share,
                "round_budget_s": f"{cfg.round_budget_seconds:g}",
                "checkpoint_every": cfg.checkpoint_every,
                "checkpoint_interval_s": f"{cfg.checkpoint_interval_seconds:g}",
                "checkpoint_only_cec": cfg.checkpoint_only_cec,
                "checkpoint_rollbacks": profile_kv.get("checkpoint_rollbacks", "0"),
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
                "step_cec_timeout": step_cec_timeout,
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
                "single_affected_nary": profile_kv.get("single_affected_nary", "0"),
                "single_affected_unary": profile_kv.get("single_affected_unary", "0"),
                "multi_affected_gates": profile_kv.get("multi_affected_gates", "0"),
                "multi_affected_xor": profile_kv.get("multi_affected_xor", "0"),
                "projection_skipped": profile_kv.get("projection_skipped", "0"),
                "shallow_s": format_float(profile_kv.get("shallow_s", 0)),
                "deep_s": format_float(profile_kv.get("deep_s", 0)),
                "shallow_trials": profile_kv.get("shallow_trials", "0"),
                "deep_trials": profile_kv.get("deep_trials", "0"),
                "serialize_s": format_float(profile_kv.get("serialize_s", 0)),
                "checkpoint_s": format_float(profile_kv.get("checkpoint_s", 0)),
                "checkpoint_cec_s": format_float(profile_kv.get("checkpoint_cec_s", 0)),
                "move_cec_s": format_float(profile_kv.get("move_cec_s", 0)),
                "aiger_write_s": format_float(profile_kv.get("aiger_write_s", 0)),
                "abc_run_s": format_float(profile_kv.get("abc_run_s", 0)),
                "cec_s": format_float(profile_kv.get("cec_s", 0)),
                "passes": profile_kv.get("passes", "1"),
                "uncheckpointed_commits": profile_kv.get("uncheckpointed_commits", "0"),
                "zero_gain_reserved": profile_kv.get("zero_gain_reserved", "0"),
                "zero_gain_positive_paths": profile_kv.get("zero_gain_positive_paths", "0"),
                "zero_gain_committed": profile_kv.get("zero_gain_committed", "0"),
                "neg_gain_explored": profile_kv.get("neg_gain_explored", "0"),
                "neg_gain_positive_paths": profile_kv.get("neg_gain_positive_paths", "0"),
                "neg_gain_committed": profile_kv.get("neg_gain_committed", "0"),
                "direct_red_found": profile_kv.get("direct_red_found", "0"),
                "direct_red_committed": profile_kv.get("direct_red_committed", "0"),
                "zero_wrapper_committed": profile_kv.get("zero_wrapper_committed", "0"),
                "sa1_committed": profile_kv.get("sa1_committed", "0"),
                "backtracks": profile_kv.get("backtracks", "0"),
                "backtrack_wins": profile_kv.get("backtrack_wins", "0"),
                "post_backtrack_improvements": profile_kv.get("post_backtrack_improvements", "0"),
                "negative_floor": cfg.negative_lookahead_floor,
                "lookahead_children": profile_kv.get("lookahead_children", "0"),
                "lookahead_truncated": profile_kv.get("lookahead_truncated", "0"),
                "input_sha256": input_sha,
                "output_sha256": output_sha,
                "output_path": rel_or_abs(bench_out, root),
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

    try:
        import resource

        raw_rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
        manifest["children_peak_rss_mb"] = round(
            raw_rss / (1024 * 1024) if platform.system() == "Darwin" else raw_rss / 1024, 2
        )
    except Exception:
        manifest["children_peak_rss_mb"] = None

    (outdir / "run_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    write_markdown_summary(outdir / "summary.md", manifest, summary_rows)
    print(f"Benchmark complete. Summary written to: {outdir / 'summary.tsv'}", flush=True)
    if failures:
        print("Benchmark validation failures detected:", file=sys.stderr)
        for item in failures:
            print(f"  - {item}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
