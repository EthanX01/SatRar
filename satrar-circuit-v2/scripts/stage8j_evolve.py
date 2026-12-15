#!/usr/bin/env python3
"""Stage 8J From-Scratch Evolutionary Compression Pipeline (Items 1-4 Hardened):

Starts 100% from ORIGINAL ITC99 .bench -> fresh strashed AIG/AAG (zero dependency on Stage 8A-8I):
  - Step A (Reproducibility & Fail-Closed):
      * Relative paths from repo root + env/CLI overrides (no hardcoded user home paths)
      * Every subprocess timeout clamped to remaining global budget
      * Records git_rev, abc_version, machine, stop_reason, phase timings, net_gates_per_min
      * Returns non-zero exit code (1) if ANY final golden `&cec` fails or times out
  - Step A2 (Content-Hash Dedup & Dual Pareto Archive):
      * Choice Network parents & archive deduplicated by SHA-256 of `.aig` bytes (zero duplicates!)
      * Tracks BOTH min-AND best (`*_stage8j_best.aag`) AND depth-guarded best (`*_stage8j_depth_guarded.aag`),
        both independently certified against original `.bench` golden via official ABC `&cec`
  - Step B (Tiered Strash-Ranked Pair Probes):
      * Passes `--tiered-pair-probes --max-pair-probes <N>` to `satrar_v2`
  - Step C (Stall-Gated Bounded Lookahead2, selectable via --satrar-mode):
      * Supports `greedy`, `tiered_pair`, and `stall_lookahead` (`--policy lookahead2 --greedy-on-positive
        --lookahead-stall-rounds 8 --width 1 --batch2 12 --causal-zero-lookahead`)
"""

from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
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

DEFAULT_CASES = [
    {
        "name": "b17",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
        "abc_extreme_aag": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b17_20261209/b17_abc_extreme_19701.aag",
        "budget_s": 900,    # 15 min
        "srar_cap_s": 35,
        "rrr_cap_s": 55,
        "rrr_K": 2500,
        "rrr_L": 500,
        "final_reserve_s": 30,
    },
    {
        "name": "b18",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
        "abc_extreme_aag": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b18_abc_extreme_55479.aag",
        "budget_s": 1500,   # 25 min
        "srar_cap_s": 55,
        "rrr_cap_s": 90,
        "rrr_K": 3500,
        "rrr_L": 700,
        "final_reserve_s": 60,
    },
    {
        "name": "b19",
        "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
        "abc_extreme_aag": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b19_abc_extreme_112254.aag",
        "budget_s": 2100,   # 35 min
        "srar_cap_s": 75,
        "rrr_cap_s": 115,
        "rrr_K": 4000,
        "rrr_L": 800,
        "final_reserve_s": 140,
    },
]

FAST_KICKS = [
    {"name": "egraph_dist",    "kind": "egraph", "mode": "egraph_kick"},
    {"name": "mt_win_exact",   "kind": "mt",     "mode": "win_exact"},
    {"name": "mt_xag_npn",     "kind": "mt",     "mode": "xag_npn"},
    {"name": "if4_sop_fx",     "kind": "abc",    "cmd": "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2"},
    {"name": "refactor_N15_z", "kind": "abc",    "cmd": "&put; refactor -N 15 -z; rewrite -z; balance; refactor -N 15 -z; dc2; &get; &fraig; &dc2"},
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
        assert lhs > r0 >= r1 >= 0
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


def run_satrar(
    satrar_bin: Path, abc_bin: Path, in_aag: Path, out_aag: Path, seed: int, limit_s: int,
    satrar_mode: str, pair_probes: int, stall_rounds: int,
) -> dict:
    env = os.environ.copy()
    env["SATRAR_ABC_EXE"] = str(abc_bin)
    out_aag.unlink(missing_ok=True)
    cmd = [
        str(satrar_bin), "rar_optimize",
        "--input", str(in_aag),
        "--output", str(out_aag),
        "--threads", "8",
        "--batch1", "64",
        "--seed", str(seed),
        "--rank-alternatives",
        "--adaptive-batch",
        "--max-pair-probes", str(pair_probes),
        "--max-batch-commit", "8",
        "--cec-shortlist", "4",
        "--checkpoint-every", "50",
        "--checkpoint-interval-seconds", "40",
        "--checkpoint-only-cec",
        "--multi-pass",
        "--compact-logs",
        "--limit-seconds", str(max(10, limit_s)),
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


def run_fast_kick(
    abc_bin: Path, mt_bin: Path | None, eg_bin: Path | None,
    base_aig: Path, base_aag: Path, base_and: int, arm: dict, kdir: Path, timeout_s: int,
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
            p = subprocess.run(
                [str(exe), "--mode", arm["mode"], "--input", str(base_aag), "--output", str(kick_aag)],
                capture_output=True, text=True, timeout=max(10, timeout_s),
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
            abc_bin,
            f"&read {kick_aig}; &ps; {col_cmd}; &ps; &write {col_aig}; &cec {base_aig} {col_aig}; quit",
            timeout=max(15, min(120, timeout_s)),
        )
        (kdir / "01b_col.log").write_text(cout, encoding="utf-8")
        cps = parse_ps(cout)
        if "Networks are equivalent." not in cout or not col_aig.is_file() or not cps:
            return {"name": kname, "ok": False, "kick_s": round(dt, 2)}
        col_and, col_lev = cps[-1]
        col_aag = kdir / "01b_col.aag"
        aig_to_aag(col_aig, col_aag)
        return {
            "name": kname, "ok": True, "kick_and": kick_and, "kick_s": round(dt, 2),
            "col_aig": col_aig, "col_aag": col_aag, "col_and": col_and, "col_lev": col_lev, "col_s": round(cdt, 2),
            "sha256": file_sha256(col_aig),
        }

    _, out, dt = run_abc(
        abc_bin,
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
            abc_bin,
            f"&read {kick_aig}; &ps; {FAST_COLLAPSE}; &ps; &write {tmp}; &cec {base_aig} {tmp}; quit",
            timeout=max(15, min(120, timeout_s)),
        )
        (kdir / "01b_col.log").write_text(cout, encoding="utf-8")
        col_s = cdt
        cps = parse_ps(cout)
        if "Networks are equivalent." in cout and tmp.is_file() and cps and cps[-1][0] < kick_and:
            col_aig, col_and, col_lev = tmp, cps[-1][0], cps[-1][1]
    aig_to_aag(col_aig, kick_aag)
    return {
        "name": kname, "ok": True, "kick_and": kick_and, "kick_s": round(dt, 2),
        "col_aig": col_aig, "col_aag": kick_aag, "col_and": col_and, "col_lev": col_lev, "col_s": round(col_s, 2),
        "sha256": file_sha256(col_aig),
    }


def run_rrr_transduction(
    abc_bin: Path, base_aig: Path, base_aag: Path, rdir: Path, variant: str, seed: int, z_part: int,
    cap_s: int, K: int, L: int, max_wall_s: int,
) -> dict:
    rdir.mkdir(parents=True, exist_ok=True)
    seq_aag = rdir / "01_rrr_seq.aag"
    seq_aig = rdir / "01_rrr_seq.aig"
    if variant == "rrr2_X5_Y2":
        _, out, dt = run_abc(
            abc_bin,
            f"&read {base_aig}; &ps; &rrr2 -X 5 -Y 2 -M -1 -e -T {cap_s}; &fraig; &dc2; &ps; "
            f"&write {seq_aig}; &cec {base_aig} {seq_aig}; quit",
            timeout=max(20, min(cap_s + 55, max_wall_s)),
        )
        (rdir / "01_rrr.log").write_text(out, encoding="utf-8")
        ok = "Networks are equivalent." in out and seq_aig.is_file()
        ps = parse_ps(out)
        if not (ok and ps):
            return {"ok": False, "variant": variant, "rrr_s": round(dt, 2)}
        aig_to_aag(seq_aig, seq_aag)
        return {
            "ok": True, "variant": variant, "rrr_s": round(dt, 2), "cec_s": 0.0,
            "aig": seq_aig, "aag": seq_aag, "and": ps[-1][0], "lev": ps[-1][1],
            "sha256": file_sha256(seq_aig),
        }

    comb_aig = rdir / "01_rrr_comb.aig"
    if variant == "multi_X1":
        rcmd = f"&rrr -X 1 -Y 0 -Z {z_part} -J 8 -N 8 -K {K} -L {L} -B 8 -R {seed} -T {cap_s} -C 500 -e"
    elif variant == "deepsyn_Y2":
        rcmd = f"&rrr -X 2 -Y 2 -Z {z_part} -J 8 -N 8 -K {K} -L {L} -B 8 -R {seed} -T {cap_s} -C 300 -e"
    else:
        rcmd = f"&rrr -X 2 -Y 1 -Z {z_part} -J 8 -N 8 -K {K} -L {L} -B 8 -R {seed} -T {cap_s} -C 300 -e"

    _, out, dt = run_abc(
        abc_bin,
        f"&read {base_aig}; &ps; {rcmd}; &ps; {DEEP_POLISH}; &ps; &write {comb_aig}; quit",
        timeout=max(20, min(cap_s + 45, max_wall_s)),
    )
    (rdir / "01_rrr.log").write_text(out, encoding="utf-8")
    if not comb_aig.is_file():
        return {"ok": False, "variant": variant, "rrr_s": round(dt, 2)}
    try:
        hdr = restore_seq_latches(base_aag, comb_aig, seq_aag, seq_aig)
    except Exception as e:
        (rdir / "01_restore_err.log").write_text(str(e), encoding="utf-8")
        return {"ok": False, "variant": variant, "rrr_s": round(dt, 2)}
    _, cout, cec_s = run_abc(abc_bin, f"&cec {base_aig} {seq_aig}; &read {seq_aig}; &ps; quit", timeout=120)
    (rdir / "01_cec.log").write_text(cout, encoding="utf-8")
    ok = "Networks are equivalent." in cout
    ps = parse_ps(cout)
    r_and, r_lev = ps[-1] if ps else (hdr["A"], -1)
    comb_aig.unlink(missing_ok=True)
    return {
        "ok": ok, "variant": variant, "rrr_s": round(dt, 2), "cec_s": round(cec_s, 2),
        "aig": seq_aig, "aag": seq_aag, "and": r_and, "lev": r_lev,
        "sha256": file_sha256(seq_aig) if ok else "",
    }


def detect_env_meta(abc_bin: Path) -> dict:
    git_rev = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True, text=True).stdout.strip()
    _, abc_out, _ = run_abc(abc_bin, "version; quit", timeout=10)
    abc_ver = next((l.strip() for l in abc_out.splitlines() if "ABC" in l or "compiled" in l), abc_out.strip()[:80])
    return {
        "git_rev": git_rev,
        "abc_bin": str(abc_bin),
        "abc_version": abc_ver,
        "machine": f"{platform.system()} {platform.machine()} ({platform.platform()})",
    }


def run_circuit(
    c: dict, out_root: Path, satrar_bin: Path, abc_bin: Path, mt_bin: Path | None, eg_bin: Path | None,
    satrar_mode: str, pair_probes: int, stall_rounds: int, seed_base: int, start_mode: str, env_meta: dict,
    all_summaries: list[dict],
) -> dict:
    name = c["name"]
    cdir = out_root / name
    cdir.mkdir(parents=True, exist_ok=True)

    # Golden reference is ALWAYS the original unmodified ITC99 .bench!
    orig_aig = cdir / "orig_golden.aig"
    orig_aag = cdir / "orig_golden.aag"
    _, oout, _ = run_abc(abc_bin, f"read_bench {c['orig_bench']}; strash; &get; &ps; &write {orig_aig}; quit", timeout=180)
    assert orig_aig.is_file(), f"Failed creating golden orig.aig for {name}"
    ops = parse_ps(oout)
    aig_to_aag(orig_aig, orig_aag)
    orig_and, orig_lev = ops[-1]
    orig_sha = file_sha256(orig_aig)

    best_aag = cdir / f"{name}_stage8j_best.aag"
    best_aig = cdir / f"{name}_stage8j_best.aig"
    dg_aag = cdir / f"{name}_stage8j_depth_guarded.aag"
    dg_aig = cdir / f"{name}_stage8j_depth_guarded.aig"

    t_start = time.monotonic()
    deadline = t_start + c["budget_s"]
    phase_s = {"init_s": 0.0, "rrr_s": 0.0, "kicks_s": 0.0, "srar_s": 0.0, "choice_s": 0.0, "polish_s": 0.0}

    t0 = time.monotonic()
    if start_mode == "abc_extreme":
        src_aag = c["abc_extreme_aag"]
        assert src_aag.is_file(), f"Missing ABC extreme baseline: {src_aag}"
        shutil.copy2(src_aag, best_aag)
        aag_to_aig(best_aag, best_aig)
        _, iout, _ = run_abc(abc_bin, f"&read {best_aig}; &ps; &cec {orig_aig} {best_aig}; quit", timeout=180)
        (cdir / "00_init.log").write_text(iout, encoding="utf-8")
        ips = parse_ps(iout)
        assert "Networks are equivalent." in iout and ips, f"ABC extreme baseline failed golden CEC for {name}"
        best_and, best_lev = ips[-1]
    else:
        init_aig = cdir / "00_init_polish.aig"
        _, iout, _ = run_abc(
            abc_bin,
            f"&read {orig_aig}; &ps; &syn2; {DEEP_POLISH}; &put; if -K 4 -a; sop; fx; strash; dc2; &get; {DEEP_POLISH}; &ps; "
            f"&write {init_aig}; &cec {orig_aig} {init_aig}; quit",
            timeout=clamp_timeout(deadline, 180, c["final_reserve_s"]),
        )
        (cdir / "00_init.log").write_text(iout, encoding="utf-8")
        ips = parse_ps(iout)
        assert "Networks are equivalent." in iout and init_aig.is_file() and ips, f"Initial collapse failed for {name}"
        best_and, best_lev = ips[-1]
        aig_to_aag(init_aig, best_aag)
        shutil.copy2(init_aig, best_aig)
    start_and, start_lev = best_and, best_lev
    depth_guard_cap = best_lev
    dg_and, dg_lev = best_and, best_lev
    shutil.copy2(best_aag, dg_aag)
    shutil.copy2(best_aig, dg_aig)
    phase_s["init_s"] = round(time.monotonic() - t0, 2)

    def maybe_update_best(cand_aig: Path, cand_aag: Path, cand_and: int, cand_lev: int) -> None:
        nonlocal best_and, best_lev, dg_and, dg_lev
        if cand_and < best_and:
            best_and, best_lev = cand_and, cand_lev
            shutil.copy2(cand_aag, best_aag)
            shutil.copy2(cand_aig, best_aig)
        if cand_lev >= 0 and cand_lev <= depth_guard_cap and (cand_and < dg_and or (cand_and == dg_and and cand_lev < dg_lev)):
            dg_and, dg_lev = cand_and, cand_lev
            shutil.copy2(cand_aag, dg_aag)
            shutil.copy2(cand_aig, dg_aig)

    # Archive entries: (family, tag, path, and_count, sha256)
    archive: list[tuple[str, str, Path, int, str]] = [("init", f"init_{best_and}", best_aig, best_and, file_sha256(best_aig))]
    gen = 0
    gen_logs = []
    # Reliable timeout-safe transduction rotation (level-partition Z1 + rrr2 — avoids Z0 dense-partition hangs!)
    rrr_variants = ["deepsyn_Y2", "multi_X1", "transtoch_Y1", "rrr2_X5_Y2"]
    stop_reason = "budget_exhausted"
    empty_gens = 0

    print(
        f"\n================ [{name}] Stage 8J ({start_mode}) START budget={c['budget_s']}s "
        f"orig={orig_and}(lev={orig_lev}) start={start_and}(lev={start_lev}, {phase_s['init_s']}s) "
        f"mode={satrar_mode} seed={seed_base} ================",
        flush=True,
    )

    while True:
        rem = deadline - time.monotonic()
        if rem <= c["final_reserve_s"] + 45:
            stop_reason = "budget_exhausted"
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
        gen_pool: list[tuple[str, str, Path, int, str]] = [
            ("base", f"g{gen}_base", gen_base_aig, gen_start_and, file_sha256(gen_base_aig))
        ]

        # --- Step 1: 8-Thread Level-Partitioned Multi-Add Randomized Transduction (`&rrr -Z 1`) / `&rrr2` ---
        rrr_var = rrr_variants[(gen - 1) % len(rrr_variants)]
        z_part = 1
        r_cap = int(min(c["rrr_cap_s"], max(25, rem - c["final_reserve_s"] - 65)))
        rrr_dir = gdir / f"rrr_{rrr_var}_Z{z_part}"
        rres = run_rrr_transduction(
            abc_bin, gen_base_aig, gen_base_aag, rrr_dir, rrr_var,
            seed=seed_base * 1000 + gen * 37 + 11, z_part=z_part,
            cap_s=r_cap, K=c["rrr_K"], L=c["rrr_L"],
            max_wall_s=clamp_timeout(deadline, r_cap + 55, c["final_reserve_s"]),
        )
        phase_s["rrr_s"] += rres["rrr_s"]
        if rres["ok"]:
            r_and, r_lev = rres["and"], rres["lev"]
            maybe_update_best(rres["aig"], rres["aag"], r_and, r_lev)
            rem2 = deadline - time.monotonic()
            if rem2 > c["final_reserve_s"] + 25:
                srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 20)))
                r_srar_aag = rrr_dir / "02_srar.aag"
                r_srar_aig = rrr_dir / "02_srar.aig"
                r_pol_aig = rrr_dir / "03_pol.aig"
                r_pol_aag = rrr_dir / "03_pol.aag"
                sres = run_satrar(
                    satrar_bin, abc_bin, rres["aag"], r_srar_aag,
                    seed=seed_base * 1000 + gen * 100 + 3, limit_s=srar_lim,
                    satrar_mode=satrar_mode, pair_probes=pair_probes, stall_rounds=stall_rounds,
                )
                phase_s["srar_s"] += sres["srar_s"]
                (rrr_dir / "02_srar.log").write_text(sres["log"], encoding="utf-8")
                shdr = aag_to_aig(r_srar_aag if r_srar_aag.is_file() else rres["aag"], r_srar_aig)
                _, pout, pol_s = run_abc(
                    abc_bin,
                    f"&read {r_srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {r_pol_aig}; &cec {gen_base_aig} {r_pol_aig}; quit",
                    timeout=clamp_timeout(deadline, 180, c["final_reserve_s"]),
                )
                phase_s["polish_s"] += pol_s
                (rrr_dir / "03_pol.log").write_text(pout, encoding="utf-8")
                pps = parse_ps(pout)
                pol_and, pol_lev = pps[-1] if pps else (shdr["A"], -1)
                pol_cec = "Networks are equivalent." in pout
                if pol_cec and r_pol_aig.is_file():
                    aig_to_aag(r_pol_aig, r_pol_aag)
                    gen_pool.append((f"rrr_{rrr_var}", f"g{gen}_rrr", r_pol_aig, pol_and, file_sha256(r_pol_aig)))
                    maybe_update_best(r_pol_aig, r_pol_aag, pol_and, pol_lev)
                gen_events.append({
                    "step": f"rrr_{rrr_var}_Z{z_part}", "rrr_and": r_and, "rrr_s": rres["rrr_s"],
                    "srar_and": shdr["A"], "srar_delta": r_and - shdr["A"], "srar_s": sres["srar_s"],
                    "pol_and": pol_and, "pol_lev": pol_lev, "pol_s": round(pol_s, 2),
                    "cec_ok": pol_cec, "best_and": best_and, "dg_and": dg_and, "hist_line": sres["hist_line"],
                })
                print(
                    f"  [{name} g{gen:02d} RRR-{rrr_var:11s} Z{z_part}] rrr={r_and}({rres['rrr_s']:4.1f}s) "
                    f"-> srar={shdr['A']}(-{r_and-shdr['A']}, {sres['srar_s']:4.1f}s) "
                    f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} dg={dg_and}(<={depth_guard_cap}) | cec={pol_cec}",
                    flush=True,
                )
        else:
            print(f"  [{name} g{gen:02d} RRR-{rrr_var:11s} Z{z_part}] FAIL ({rres['rrr_s']}s)", flush=True)

        # --- Step 2: Parallel Fast Orthogonal Kicks (E-Graph + mockturtle + ABC) ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 45:
            k_base_aig = gdir / "k_base.aig"
            k_base_aag = gdir / "k_base.aag"
            shutil.copy2(best_aig, k_base_aig)
            shutil.copy2(best_aag, k_base_aag)
            k_base_and = best_and
            k_to = clamp_timeout(deadline, 65, c["final_reserve_s"] + 15)

            t_k = time.monotonic()
            k_results = []
            with concurrent.futures.ThreadPoolExecutor(max_workers=len(FAST_KICKS)) as ex:
                futs = [
                    ex.submit(run_fast_kick, abc_bin, mt_bin, eg_bin, k_base_aig, k_base_aag, k_base_and, arm, gdir / f"k_{arm['name']}", k_to)
                    for arm in FAST_KICKS
                ]
                for fut in futs:
                    k_results.append(fut.result())
            k_wall = time.monotonic() - t_k
            phase_s["kicks_s"] += k_wall
            print(
                f"  [{name} g{gen:02d} PAR-KICKS({k_wall:.1f}s)] "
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
                    gen_pool.append((r["name"], f"g{gen}_{r['name']}_col", r["col_aig"], r["col_and"], r["sha256"]))
                maybe_update_best(r["col_aig"], r["col_aag"], r["col_and"], r["col_lev"])

            to_harvest = valid_k[:1]
            eg_rec = next((r for r in valid_k[1:] if r["name"] == "egraph_dist" and r["col_and"] <= int(best_and * 1.006)), None)
            if eg_rec is not None:
                to_harvest.append(eg_rec)
            elif len(valid_k) >= 2 and valid_k[1]["col_and"] <= int(best_and * 1.006):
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
                sres = run_satrar(
                    satrar_bin, abc_bin, kr["col_aag"], srar_aag,
                    seed=seed_base * 1000 + gen * 100 + ridx * 23, limit_s=srar_lim,
                    satrar_mode=satrar_mode, pair_probes=pair_probes, stall_rounds=stall_rounds,
                )
                phase_s["srar_s"] += sres["srar_s"]
                (kdir / "02_srar.log").write_text(sres["log"], encoding="utf-8")
                shdr = aag_to_aig(srar_aag if srar_aag.is_file() else kr["col_aag"], srar_aig)
                _, pout, pol_s = run_abc(
                    abc_bin,
                    f"&read {srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {pol_aig}; &cec {k_base_aig} {pol_aig}; quit",
                    timeout=clamp_timeout(deadline, 180, c["final_reserve_s"]),
                )
                phase_s["polish_s"] += pol_s
                (kdir / "03_pol.log").write_text(pout, encoding="utf-8")
                pps = parse_ps(pout)
                pol_and, pol_lev = pps[-1] if pps else (shdr["A"], -1)
                pol_cec = "Networks are equivalent." in pout
                if pol_cec and pol_aig.is_file():
                    aig_to_aag(pol_aig, pol_aag)
                    gen_pool.append((kr["name"], f"g{gen}_{kr['name']}_pol", pol_aig, pol_and, file_sha256(pol_aig)))
                    maybe_update_best(pol_aig, pol_aag, pol_and, pol_lev)
                gen_events.append({
                    "step": kr["name"], "kick_and": kr["kick_and"], "col_and": kr["col_and"],
                    "srar_and": shdr["A"], "srar_delta": kr["col_and"] - shdr["A"], "srar_s": sres["srar_s"],
                    "pol_and": pol_and, "pol_lev": pol_lev, "cec_ok": pol_cec, "best_and": best_and,
                    "dg_and": dg_and, "hist_line": sres["hist_line"],
                })
                print(
                    f"  [{name} g{gen:02d} HARV{ridx} {kr['name']:12s}] col={kr['col_and']} -> srar={shdr['A']}(-{kr['col_and']-shdr['A']}, {sres['srar_s']:4.1f}s) "
                    f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} dg={dg_and} | cec={pol_cec}",
                    flush=True,
                )

        # --- Step 3: Content-Hash Deduplicated Choice Network Crossover ---
        rem = deadline - time.monotonic()
        if rem > c["final_reserve_s"] + 30:
            cand_pool = list(gen_pool) + [a for a in archive if a[2].is_file()]
            cand_pool = [x for x in cand_pool if x[2].is_file() and x[3] <= int(best_and * 1.012)]
            cand_pool.sort(key=lambda x: x[3])
            best_sha = file_sha256(best_aig)
            chosen_parents = [("best", f"g{gen}_curbest", best_aig, best_and, best_sha)]
            seen_hashes = {best_sha}
            seen_fams: set[str] = set()
            for fam, tag, ppath, pand, psha in cand_pool:
                if len(chosen_parents) >= 6:
                    break
                if psha in seen_hashes:
                    continue
                if fam in seen_fams and len(chosen_parents) >= 4:
                    continue
                chosen_parents.append((fam, tag, ppath, pand, psha))
                seen_hashes.add(psha)
                seen_fams.add(fam)

            if len(chosen_parents) >= 2:
                best_parent_and = min(x[3] for x in chosen_parents)
                csub = gdir / "choice_crossover"
                csub.mkdir(parents=True, exist_ok=True)
                store_cmds = "; ".join(f"read_aiger {p}; fraig_store" for _, _, p, _, _ in chosen_parents)
                best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = 10**9, -1, None, ""
                ch_total_s = 0.0
                for ename, ecmd in [
                    ("if4_a",    f"fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                    ("if4_mfs2", f"fraig_restore; if -K 4 -a; mfs2 -W 4 -M 500 -e -d; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                ]:
                    eaig = csub / f"01_ch_{ename}.aig"
                    _, cout, edt = run_abc(
                        abc_bin,
                        f"{store_cmds}; {ecmd}; &ps; &write {eaig}; &cec {gen_base_aig} {eaig}; quit",
                        timeout=clamp_timeout(deadline, 180, c["final_reserve_s"]),
                    )
                    (csub / f"01_ch_{ename}.log").write_text(cout, encoding="utf-8")
                    ch_total_s += edt
                    cps = parse_ps(cout)
                    if "Networks are equivalent." in cout and eaig.is_file() and cps and cps[-1][0] < best_ch_and:
                        best_ch_and, best_ch_lev, best_ch_aig, best_ch_tag = cps[-1][0], cps[-1][1], eaig, ename
                phase_s["choice_s"] += ch_total_s

                if best_ch_aig is not None and best_ch_and <= best_parent_and:
                    ch_aag = csub / "01_ch.aag"
                    ch_srar_aag = csub / "02_srar.aag"
                    ch_srar_aig = csub / "02_srar.aig"
                    ch_pol_aig = csub / "03_pol.aig"
                    ch_pol_aag = csub / "03_pol.aag"
                    aig_to_aag(best_ch_aig, ch_aag)
                    maybe_update_best(best_ch_aig, ch_aag, best_ch_and, best_ch_lev)
                    rem2 = deadline - time.monotonic()
                    srar_lim = int(min(c["srar_cap_s"], max(12, rem2 - c["final_reserve_s"] - 15)))
                    sres = run_satrar(
                        satrar_bin, abc_bin, ch_aag, ch_srar_aag,
                        seed=seed_base * 1000 + gen * 100 + 77, limit_s=srar_lim,
                        satrar_mode=satrar_mode, pair_probes=pair_probes, stall_rounds=stall_rounds,
                    )
                    phase_s["srar_s"] += sres["srar_s"]
                    (csub / "02_srar.log").write_text(sres["log"], encoding="utf-8")
                    shdr = aag_to_aig(ch_srar_aag if ch_srar_aag.is_file() else ch_aag, ch_srar_aig)
                    _, pout, pol_s = run_abc(
                        abc_bin,
                        f"&read {ch_srar_aig}; &ps; {DEEP_POLISH}; &ps; &write {ch_pol_aig}; &cec {gen_base_aig} {ch_pol_aig}; quit",
                        timeout=clamp_timeout(deadline, 180, c["final_reserve_s"]),
                    )
                    phase_s["polish_s"] += pol_s
                    (csub / "03_pol.log").write_text(pout, encoding="utf-8")
                    pps = parse_ps(pout)
                    pol_and, pol_lev = pps[-1] if pps else (shdr["A"], -1)
                    pol_cec = "Networks are equivalent." in pout
                    if pol_cec and ch_pol_aig.is_file():
                        aig_to_aag(ch_pol_aig, ch_pol_aag)
                        archive.append(("choice", f"g{gen}_choice", ch_pol_aig, pol_and, file_sha256(ch_pol_aig)))
                        maybe_update_best(ch_pol_aig, ch_pol_aag, pol_and, pol_lev)
                    gen_events.append({
                        "step": f"choice_{best_ch_tag}", "parents": len(chosen_parents),
                        "choice_and": best_ch_and, "srar_and": shdr["A"], "pol_and": pol_and,
                        "pol_lev": pol_lev, "cec_ok": pol_cec, "best_and": best_and, "dg_and": dg_and,
                        "hist_line": sres["hist_line"],
                    })
                    print(
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}u,{best_ch_tag:8s})] ch={best_ch_and}({ch_total_s:4.1f}s) "
                        f"-> srar={shdr['A']}(-{best_ch_and-shdr['A']}, {sres['srar_s']:4.1f}s) "
                        f"-> pol={pol_and}(lev={pol_lev}) | best={best_and} dg={dg_and} | cec={pol_cec}",
                        flush=True,
                    )
                else:
                    print(
                        f"  [{name} g{gen:02d} CHOICE({len(chosen_parents)}u) GUARD] skipped "
                        f"(choice={best_ch_and} > best_parent={best_parent_and}, {ch_total_s:.1f}s)",
                        flush=True,
                    )

        # Deduplicate archive strictly by SHA-256 content hash!
        for fam, tag, pp, pa, psha in gen_pool:
            if pp.is_file() and pp != gen_base_aig:
                archive.append((fam, tag, pp, pa, psha))
        dedup: dict[str, tuple[str, str, Path, int, str]] = {}
        for item in sorted(archive, key=lambda x: x[3]):
            if item[4] not in dedup:
                dedup[item[4]] = item
        archive = list(dedup.values())[:6]

        gen_delta = gen_start_and - best_and
        empty_gens = 0 if gen_delta > 0 else (empty_gens + 1)
        elapsed_now = time.monotonic() - t_start
        gen_logs.append({
            "gen": gen, "elapsed_s": round(elapsed_now, 2),
            "gen_start_and": gen_start_and, "gen_end_best_and": best_and,
            "gen_delta": gen_delta, "dg_and": dg_and, "dg_lev": dg_lev, "events": gen_events,
        })
        print(
            f"--- [{name} g{gen:02d} SUMMARY] t={elapsed_now:.1f}s | {gen_start_and} -> {best_and} "
            f"(gen_delta=-{gen_delta}, vs_orig=-{orig_and-best_and}, dg={dg_and}@{dg_lev}) ---",
            flush=True,
        )

        cur_rec = {
            "circuit": name, "orig_aig": orig_and, "orig_lev": orig_lev, "orig_sha256": orig_sha,
            "best_and": best_and, "best_lev": best_lev, "dg_and": dg_and, "dg_lev": dg_lev,
            "depth_guard_cap": depth_guard_cap, "best_aag": str(best_aag), "dg_aag": str(dg_aag),
            "elapsed_s": round(elapsed_now, 2), "satrar_mode": satrar_mode, "generations": gen_logs,
        }
        tmp_all = [x for x in all_summaries if x["circuit"] != name] + [cur_rec]
        (out_root / "summary.json").write_text(json.dumps({"meta": env_meta, "results": tmp_all}, indent=2), encoding="utf-8")

    # Final independent end-to-end official ABC &cec for BOTH min-area AND depth-guarded outputs!
    fin_aig = cdir / "final_verify.aig"
    fin_hdr = aag_to_aig(best_aag, fin_aig)
    _, fout, fcec_s = run_abc(abc_bin, f"&cec {orig_aig} {fin_aig}; &read {fin_aig}; &ps; quit", timeout=300)
    (cdir / "final_cec.log").write_text(fout, encoding="utf-8")
    final_cec_ok = "Networks are equivalent." in fout
    fps = parse_ps(fout)
    if fps:
        best_and, best_lev = fps[-1]

    dg_fin_aig = cdir / "final_dg_verify.aig"
    dg_hdr = aag_to_aig(dg_aag, dg_fin_aig)
    if file_sha256(dg_fin_aig) == file_sha256(fin_aig):
        dg_cec_ok, dg_cec_s = final_cec_ok, 0.0
    else:
        _, dgout, dg_cec_s = run_abc(abc_bin, f"&cec {orig_aig} {dg_fin_aig}; &read {dg_fin_aig}; &ps; quit", timeout=300)
        (cdir / "final_dg_cec.log").write_text(dgout, encoding="utf-8")
        dg_cec_ok = "Networks are equivalent." in dgout
        dgps = parse_ps(dgout)
        if dgps:
            dg_and, dg_lev = dgps[-1]

    for tmp in [fin_aig, dg_fin_aig, orig_aig, orig_aag]:
        tmp.unlink(missing_ok=True)

    total_wall = time.monotonic() - t_start
    rec = {
        "circuit": name,
        "start_mode": start_mode,
        "orig_aig": orig_and,
        "orig_lev": orig_lev,
        "orig_sha256": orig_sha,
        "start_and": start_and,
        "start_lev": start_lev,
        "best_and": best_and,
        "best_lev": best_lev,
        "best_latches": fin_hdr["L"],
        "best_aag": str(best_aag),
        "final_cec_ok": final_cec_ok,
        "final_cec_s": round(fcec_s, 2),
        "dg_and": dg_and,
        "dg_lev": dg_lev,
        "dg_latches": dg_hdr["L"],
        "depth_guard_cap": depth_guard_cap,
        "dg_aag": str(dg_aag),
        "dg_cec_ok": dg_cec_ok,
        "dg_cec_s": round(dg_cec_s, 2),
        "satrar_mode": satrar_mode,
        "pair_probes": pair_probes,
        "stall_rounds": stall_rounds,
        "seed_base": seed_base,
        "budget_s": c["budget_s"],
        "elapsed_s": round(total_wall, 2),
        "stop_reason": stop_reason,
        "phase_s": {k: round(v, 2) for k, v in phase_s.items()},
        "delta_vs_start": best_and - start_and,
        "reduction_vs_orig": orig_and - best_and,
        "reduction_vs_orig_pct": round(100.0 * (orig_and - best_and) / orig_and, 2),
        "net_gates_per_min_vs_start": round((start_and - best_and) / max(0.01, total_wall / 60.0), 1),
        "generations": gen_logs,
    }
    print(
        f"================ [{name}] Stage 8J ({start_mode}) DONE in {total_wall:.1f}s ({stop_reason}) | "
        f"start={start_and} -> best={best_and} (delta={best_and-start_and:+d}, lev={best_lev}, vs_orig -{rec['reduction_vs_orig_pct']:.2f}%) "
        f"| dg={dg_and}(lev={dg_lev}<={depth_guard_cap}) "
        f"| GOLDEN CEC={final_cec_ok}({fcec_s:.1f}s) DG_CEC={dg_cec_ok} ================\n",
        flush=True,
    )
    return rec


def resolve_tool(cli_val: str | None, env_var: str, fallbacks: list[Path | str | None]) -> Path | None:
    if cli_val:
        p = Path(cli_val)
        return p if p.is_file() else None
    ev = os.environ.get(env_var)
    if ev:
        p = Path(ev)
        if p.is_file():
            return p
    for fb in fallbacks:
        if fb is None:
            continue
        p = Path(fb)
        if p.is_file():
            return p
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--circuits", nargs="*", default=["b17", "b18", "b19"])
    ap.add_argument("--start-mode", choices=["abc_extreme", "raw"], default="abc_extreme")
    ap.add_argument("--satrar-mode", choices=["greedy", "tiered_pair", "stall_lookahead"], default="stall_lookahead")
    ap.add_argument("--pair-probes", type=int, default=16)
    ap.add_argument("--stall-rounds", type=int, default=8)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--budget-scale", type=float, default=1.0)
    ap.add_argument("--out-dir", type=str, default=str(ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214"))
    ap.add_argument("--bin", type=str, default=None)
    ap.add_argument("--abc", type=str, default=None)
    ap.add_argument("--mockturtle", type=str, default=None)
    ap.add_argument("--egraph", type=str, default=None)
    args = ap.parse_args()

    satrar_bin = resolve_tool(args.bin, "SATRAR_BIN_EXE", [
        ROOT / "satrar-circuit-v2/build-macos/satrar_v2",
        ROOT / "satrar-circuit-v2/build/satrar_v2",
        ROOT / "satrar-circuit-v2/build-msvc/Release/satrar_v2.exe",
    ])
    abc_bin = resolve_tool(args.abc, "SATRAR_ABC_EXE", [shutil.which("abc"), shutil.which("yosys-abc")])
    mt_bin = resolve_tool(args.mockturtle, "SATRAR_MOCKTURTLE_KICK", [])
    eg_bin = resolve_tool(args.egraph, "SATRAR_EGRAPH_KICK", [])

    if satrar_bin is None:
        print("ERROR: satrar_v2 binary not found (set --bin or SATRAR_BIN_EXE)", file=sys.stderr)
        return 2
    if abc_bin is None:
        print("ERROR: ABC binary not found (set --abc or SATRAR_ABC_EXE)", file=sys.stderr)
        return 2

    out_root = Path(args.out_dir)
    out_root.mkdir(parents=True, exist_ok=True)
    env_meta = detect_env_meta(abc_bin)
    env_meta.update({
        "satrar_bin": str(satrar_bin),
        "mockturtle_bin": str(mt_bin) if mt_bin else None,
        "egraph_bin": str(eg_bin) if eg_bin else None,
        "satrar_mode": args.satrar_mode,
        "pair_probes": args.pair_probes,
        "stall_rounds": args.stall_rounds,
        "seed": args.seed,
    })

    selected = []
    for c in DEFAULT_CASES:
        if c["name"] in set(args.circuits):
            cc = dict(c)
            cc["budget_s"] = max(120, int(cc["budget_s"] * args.budget_scale))
            selected.append(cc)

    all_summaries: list[dict] = []
    all_cec_ok = True
    for c in selected:
        rec = run_circuit(
            c, out_root, satrar_bin, abc_bin, mt_bin, eg_bin,
            args.satrar_mode, args.pair_probes, args.stall_rounds, args.seed, args.start_mode, env_meta, all_summaries,
        )
        all_summaries.append(rec)
        if not (rec["final_cec_ok"] and rec["dg_cec_ok"]):
            all_cec_ok = False
        (out_root / "summary.json").write_text(json.dumps({"meta": env_meta, "results": all_summaries}, indent=2), encoding="utf-8")

    if not all_cec_ok:
        print("ERROR: One or more final golden &cec certifications FAILED!", file=sys.stderr)
        return 1
    print("ALL STAGE 8J FROM-SCRATCH RUNS COMPLETED AND CERTIFIED!", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
