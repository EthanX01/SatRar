#!/usr/bin/env python3
"""Certified hybrid pipeline: ABC synthesis + unit-area technology mapping -> Stage 7 SatRAR.

Preserves original BENCH primary input/output ordering and DFF (Q, D) latches.
Verifies BOTH (original vs ABC-mapped) and (original vs final SatRAR) via independent `yosys-abc &cec`.
"""

from __future__ import annotations

import argparse
import csv
import datetime as dt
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
from typing import Dict, List, Optional, Tuple


# Explicit ABC alias expansions (so no external abc.rc is required for yosys-abc).
RESYN2 = [
    "balance",
    "rewrite",
    "refactor",
    "balance",
    "rewrite",
    "rewrite -z",
    "balance",
    "refactor -z",
    "rewrite -z",
    "balance",
]

COMPRESS2RS = [
    "balance -l",
    "resub -K 6 -l",
    "rewrite -l",
    "resub -K 6 -N 2 -l",
    "refactor -l",
    "resub -K 8 -l",
    "balance -l",
    "resub -K 8 -N 2 -l",
    "rewrite -l",
    "resub -K 10 -l",
    "rewrite -z -l",
    "resub -K 10 -N 2 -l",
    "balance -l",
    "resub -K 12 -l",
    "refactor -z -l",
    "resub -K 12 -N 2 -l",
    "rewrite -z -l",
    "balance -l",
]

ABC_RECIPES: Dict[str, List[str]] = {
    "resyn2_x3_map": ["strash"] + (RESYN2 + COMPRESS2RS) * 3 + ["map -a"],
    "iter3_map": (
        ["strash"]
        + RESYN2
        + COMPRESS2RS
        + ["map -a", "strash"]
        + RESYN2
        + COMPRESS2RS
        + ["map -a", "strash"]
        + RESYN2
        + COMPRESS2RS
        + ["dch", "map -a"]
    ),
    "dch_map": ["strash", "dch", "map -a"],
    "resyn2_dch_map": ["strash"] + RESYN2 + COMPRESS2RS + ["dch", "map -a"],
}

GATE_RE = re.compile(r"^\.gate\s+(\S+)\s+(.*)$")
CELL_RE = re.compile(r"^(AND|NAND|OR|NOR|NOT|BUF|ZERO|ONE)(\d*)$", re.I)


def repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def detect_binary(root: Path, explicit: Optional[str]) -> Path:
    if explicit:
        return Path(explicit).expanduser().resolve()
    for rel in (
        "satrar-circuit-v2/build-macos/satrar_v2",
        "satrar-circuit-v2/build/satrar_v2",
        "satrar-circuit-v2/build-msvc/Release/satrar_v2.exe",
    ):
        p = root / rel
        if p.is_file():
            return p.resolve()
    raise FileNotFoundError("Could not find satrar_v2 binary; pass --binary.")


def detect_abc(explicit: Optional[str]) -> Path:
    if explicit:
        return Path(explicit).expanduser().resolve()
    for cand in (os.environ.get("SATRAR_ABC_EXE"), shutil.which("yosys-abc"), shutil.which("abc")):
        if cand and Path(cand).is_file():
            return Path(cand).resolve()
    raise FileNotFoundError("Could not find yosys-abc or abc executable; pass --abc.")


def read_bench_boundary(bench_path: Path) -> Tuple[List[str], List[str], List[Tuple[str, str]]]:
    inputs: List[str] = []
    outputs: List[str] = []
    dffs: List[Tuple[str, str]] = []
    in_re = re.compile(r"^\s*INPUT\s*\(\s*([^)]+)\s*\)\s*$", re.I)
    out_re = re.compile(r"^\s*OUTPUT\s*\(\s*([^)]+)\s*\)\s*$", re.I)
    dff_re = re.compile(r"^\s*([^=\s]+)\s*=\s*DFF\s*\(\s*([^)]+)\s*\)\s*$", re.I)
    with bench_path.open("r", encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            m = in_re.match(line)
            if m:
                inputs.append(m.group(1).strip())
                continue
            m = out_re.match(line)
            if m:
                outputs.append(m.group(1).strip())
                continue
            m = dff_re.match(line)
            if m:
                dffs.append((m.group(1).strip(), m.group(2).strip()))
    return inputs, outputs, dffs


def parse_pins(rest: str) -> Dict[str, str]:
    pins: Dict[str, str] = {}
    for tok in rest.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            pins[k.strip()] = v.strip()
    return pins


def blif_to_bench(
    blif_path: Path,
    bench_out: Path,
    orig_inputs: List[str],
    orig_outputs: List[str],
    orig_dffs: List[Tuple[str, str]],
) -> Dict[str, int]:
    """Convert ABC mapped BLIF to native BENCH preserving original PI/PO and DFF (Q, D) order."""
    blif_inputs: List[str] = []
    blif_outputs: List[str] = []
    latches: List[Tuple[str, str]] = []  # (D, Q)
    gates: List[Tuple[str, str, List[str]]] = []  # (out, kind, fanins)
    aliases: Dict[str, str] = {}  # net -> target net or CONST0/CONST1

    def join_lines(path: Path) -> List[str]:
        logical: List[str] = []
        buf: List[str] = []
        with path.open("r", encoding="utf-8", errors="replace") as f:
            for raw in f:
                s = raw.strip()
                if not s or s.startswith("#"):
                    continue
                if s.endswith("\\"):
                    buf.append(s[:-1].strip())
                else:
                    if buf:
                        buf.append(s)
                        logical.append(" ".join(buf))
                        buf = []
                    else:
                        logical.append(s)
        if buf:
            logical.append(" ".join(buf))
        return logical

    lines = join_lines(blif_path)
    idx = 0
    while idx < len(lines):
        line = lines[idx]
        idx += 1
        if line.startswith(".model") or line == ".end":
            continue
        if line.startswith(".inputs"):
            blif_inputs.extend(t for t in line.split()[1:] if t)
            continue
        if line.startswith(".outputs"):
            blif_outputs.extend(t for t in line.split()[1:] if t)
            continue
        if line.startswith(".latch"):
            toks = line.split()
            if len(toks) < 3:
                raise RuntimeError(f"Malformed .latch line: {line}")
            latches.append((toks[1], toks[2]))
            continue
        if line.startswith(".barbuf"):
            toks = line.split()
            if len(toks) != 3:
                raise RuntimeError(f"Malformed .barbuf line: {line}")
            aliases[toks[2]] = toks[1]
            continue
        if line.startswith(".names"):
            toks = line.split()[1:]
            cubes: List[str] = []
            while idx < len(lines) and not lines[idx].startswith("."):
                cubes.append(lines[idx])
                idx += 1
            if len(toks) == 1:
                out_net = toks[0]
                is_one = any(c.strip() == "1" for c in cubes)
                aliases[out_net] = "CONST1" if is_one else "CONST0"
            elif len(toks) == 2:
                in_net, out_net = toks[0], toks[1]
                if any(c.split() == ["1", "1"] for c in cubes):
                    aliases[out_net] = in_net
                elif any(c.split() == ["0", "1"] for c in cubes):
                    gates.append((out_net, "NOT", [in_net]))
                else:
                    aliases[out_net] = "CONST0"
            else:
                raise RuntimeError(f"Unsupported multi-input .names in mapped BLIF: {line}")
            continue
        m = GATE_RE.match(line)
        if not m:
            raise RuntimeError(f"Unrecognized BLIF line: {line}")
        cell, rest = m.group(1), m.group(2)
        cm = CELL_RE.match(cell)
        if not cm:
            raise RuntimeError(f"Unsupported mapped cell '{cell}' in {line}")
        kind = cm.group(1).upper()
        pins = parse_pins(rest)
        if "Y" not in pins:
            raise RuntimeError(f"Missing output pin Y in {line}")
        out_net = pins["Y"]
        fanins = [pins[k] for k in sorted(k for k in pins if k != "Y")]
        if kind == "ZERO":
            aliases[out_net] = "CONST0"
        elif kind == "ONE":
            aliases[out_net] = "CONST1"
        elif kind == "BUF":
            if len(fanins) != 1:
                raise RuntimeError(f"BUF expects 1 fanin: {line}")
            aliases[out_net] = fanins[0]
        else:
            gates.append((out_net, kind, fanins))

    def resolve(net: str) -> str:
        seen = set()
        cur = net
        while cur in aliases:
            if cur in seen:
                raise RuntimeError(f"Alias cycle detected at {cur}")
            seen.add(cur)
            cur = aliases[cur]
        return cur

    # Verify PI and DFF counts match original boundary.
    if orig_inputs and len(blif_inputs) != len(orig_inputs):
        raise RuntimeError(f"PI count mismatch: orig={len(orig_inputs)} blif={len(blif_inputs)}")
    if len(latches) != len(orig_dffs):
        raise RuntimeError(f"DFF count mismatch: orig={len(orig_dffs)} blif={len(latches)}")

    # Map original Q -> mapped D in exact original DFF order (ABC preserves latch order/names).
    latch_by_q = {q: d for d, q in latches}
    ordered_dffs: List[Tuple[str, str]] = []
    if orig_dffs:
        if all(q in latch_by_q for q, _ in orig_dffs):
            for q, _ in orig_dffs:
                ordered_dffs.append((q, resolve(latch_by_q[q])))
        else:
            for (orig_q, _), (d, _q) in zip(orig_dffs, latches):
                ordered_dffs.append((orig_q, resolve(d)))

    # Resolve all gate fanins and track defined nets.
    final_inputs = orig_inputs if orig_inputs else blif_inputs
    defined_nets = set(final_inputs) | {q for q, _ in ordered_dffs}
    final_gates: List[Tuple[str, str, List[str]]] = []
    for out_net, kind, fanins in gates:
        final_gates.append((out_net, kind, [resolve(x) for x in fanins]))
        defined_nets.add(out_net)

    # Ensure every PO and every DFF D-input refers to a defined net (never bare CONST0/CONST1).
    extra_bufs: List[Tuple[str, str, List[str]]] = []
    const_helpers: Dict[str, str] = {}

    def ensure_net(name: str, preferred_name: Optional[str] = None) -> str:
        if name in ("CONST0", "CONST1"):
            if preferred_name and preferred_name not in defined_nets:
                extra_bufs.append((preferred_name, "BUF", [name]))
                defined_nets.add(preferred_name)
                return preferred_name
            if name not in const_helpers:
                helper = f"satrar_abc_{name.lower()}"
                while helper in defined_nets:
                    helper += "_"
                extra_bufs.append((helper, "BUF", [name]))
                defined_nets.add(helper)
                const_helpers[name] = helper
            return const_helpers[name]
        return name

    # Preserve exact original OUTPUT list (including duplicate POs like b19).
    final_outputs: List[str] = []
    output_list = orig_outputs if orig_outputs else blif_outputs
    blif_out_set = set(blif_outputs)
    for po in output_list:
        resolved = resolve(po)
        if resolved in ("CONST0", "CONST1"):
            if po not in defined_nets:
                extra_bufs.append((po, "BUF", [resolved]))
                defined_nets.add(po)
            final_outputs.append(po)
        elif po in defined_nets:
            final_outputs.append(po)
        elif resolved in defined_nets:
            # PO was aliased by ABC (.barbuf / BUF) to another net: preserve exact PO name if needed,
            # or emit the resolved net directly in OUTPUT() without adding a BUF gate!
            final_outputs.append(resolved)
        elif po in blif_out_set:
            raise RuntimeError(f"BLIF PO {po} resolved to undefined net {resolved}")
        else:
            raise RuntimeError(f"Original PO {po} missing from BLIF")

    resolved_dffs: List[Tuple[str, str]] = []
    for q, d in ordered_dffs:
        d_net = ensure_net(d)
        resolved_dffs.append((q, d_net))

    all_gates = final_gates + extra_bufs
    with bench_out.open("w", encoding="utf-8") as w:
        w.write(f"# Converted from ABC mapped BLIF: {blif_path.name}\n")
        for pi in final_inputs:
            w.write(f"INPUT({pi})\n")
        for po in final_outputs:
            w.write(f"OUTPUT({po})\n")
        for q, d in resolved_dffs:
            w.write(f"{q} = DFF({d})\n")
        for out_net, kind, fanins in all_gates:
            w.write(f"{out_net} = {kind}({', '.join(fanins)})\n")

    return {
        "inputs": len(final_inputs),
        "outputs": len(final_outputs),
        "dffs": len(resolved_dffs),
        "gates": len(all_gates),
        "extra_const_bufs": len(extra_bufs),
    }


def run_abc_cec(abc: Path, orig_bench: Path, cand_bench: Path, workdir: Path, tag: str) -> Tuple[bool, float, str]:
    aig_orig = workdir / f"{tag}_orig.aig"
    aig_cand = workdir / f"{tag}_cand.aig"
    script = workdir / f"{tag}_cec.abc"
    script.write_text(
        f"read_bench {orig_bench}\nstrash\n&get\n&write {aig_orig}\n"
        f"read_bench {cand_bench}\nstrash\n&get\n&write {aig_cand}\n"
        f"&cec {aig_orig} {aig_cand}\nquit\n",
        encoding="utf-8",
    )
    t0 = time.monotonic()
    proc = subprocess.run([str(abc), "-s", "-f", str(script)], capture_output=True, text=True)
    dt_s = time.monotonic() - t0
    out = proc.stdout + "\n" + proc.stderr
    for p in (aig_orig, aig_cand):
        if p.exists():
            p.unlink()
    eq = proc.returncode == 0 and "Networks are equivalent" in out and "NOT EQUIVALENT" not in out.upper()
    return eq, dt_s, out.strip()


def read_satrar_stats(binary: Path, bench: Path, abc: Path) -> Tuple[int, int]:
    env = os.environ.copy()
    env["SATRAR_ABC_EXE"] = str(abc)
    script = f'read "{bench}"\nquit\n'
    proc = subprocess.run(
        [str(binary)],
        input=script,
        capture_output=True,
        text=True,
        env=env,
        timeout=60,
        check=True,
    )
    text = proc.stdout + "\n" + proc.stderr
    gates = -1
    dff = 0
    for line in text.splitlines():
        m = re.match(r"read pi=\d+ po=\d+ gates=(\d+) wires=\d+", line.strip())
        if m:
            gates = int(m.group(1))
        elif line.strip().startswith("gates "):
            m_dff = re.search(r"\bdff=(\d+)", line)
            if m_dff:
                dff = int(m_dff.group(1))
    if gates < 0:
        raise RuntimeError(f"Could not parse stats output: {text}")
    return gates, dff


def run_abc_recipe(
    abc: Path,
    genlib: Path,
    input_bench: Path,
    recipe_name: str,
    commands: List[str],
    workdir: Path,
    orig_inputs: List[str],
    orig_outputs: List[str],
    orig_dffs: List[Tuple[str, str]],
    binary: Path,
) -> Dict[str, object]:
    rdir = workdir / f"abc_{recipe_name}"
    rdir.mkdir(parents=True, exist_ok=True)
    blif_path = rdir / "mapped.blif"
    bench_path = rdir / "mapped.bench"
    script_path = rdir / "run.abc"
    log_path = rdir / "abc.log"
    lines = [
        f"read_genlib {genlib}",
        f"read_bench {input_bench}",
        "print_stats",
        *commands,
        "print_stats",
        f"write_blif {blif_path}",
        "quit",
    ]
    script_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    t0 = time.monotonic()
    proc = subprocess.run([str(abc), "-f", str(script_path)], capture_output=True, text=True)
    abc_s = time.monotonic() - t0
    log_path.write_text(proc.stdout + "\n" + proc.stderr, encoding="utf-8")
    if proc.returncode != 0 or not blif_path.is_file():
        return {"recipe": recipe_name, "ok": False, "abc_s": abc_s, "error": f"abc rc={proc.returncode}"}
    try:
        conv_info = blif_to_bench(blif_path, bench_path, orig_inputs, orig_outputs, orig_dffs)
        gates, dff = read_satrar_stats(binary, bench_path, abc)
        eq, cec_s, _ = run_abc_cec(abc, input_bench, bench_path, rdir, recipe_name)
    except Exception as ex:
        return {"recipe": recipe_name, "ok": False, "abc_s": abc_s, "error": str(ex)}
    return {
        "recipe": recipe_name,
        "ok": eq,
        "gates": gates,
        "dff": dff,
        "abc_s": abc_s,
        "cec_s": cec_s,
        "cec": "equivalent" if eq else "FAILED",
        "bench": bench_path,
        "conv": conv_info,
    }


def parse_kv(line: str) -> Dict[str, str]:
    kv: Dict[str, str] = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            kv[k] = v
    return kv


def main() -> int:
    ap = argparse.ArgumentParser(description="Hybrid ABC+map -> Stage 7 SatRAR certified pipeline.")
    ap.add_argument("--input", required=True, help="Original input .bench file.")
    ap.add_argument("--outdir", required=True, help="Output directory.")
    ap.add_argument("--genlib", default=None, help="Unit-area genlib path (defaults to configs/unit_area_5in.genlib).")
    ap.add_argument(
        "--abc-recipe",
        default="best",
        choices=["best", *ABC_RECIPES.keys()],
        help="ABC synthesis+map recipe (default: best tries all recipes and keeps lowest CEC-verified gate count).",
    )
    ap.add_argument("--limit-seconds", type=float, default=300.0, help="Stage 7 SatRAR time limit in seconds.")
    ap.add_argument("--stall-seconds", type=float, default=600.0, help="Stall early-stop seconds for SatRAR.")
    ap.add_argument("--seed", type=int, default=3, help="Random seed for SatRAR.")
    ap.add_argument("--step-cec", action="store_true", help="Use strict per-step CEC instead of checkpoint-only CEC.")
    ap.add_argument("--abc-only", action="store_true", help="Stop after ABC synthesis + mapping + CEC certification.")
    ap.add_argument("--binary", default=None, help="Path to satrar_v2 binary.")
    ap.add_argument("--abc", default=None, help="Path to yosys-abc binary.")
    args = ap.parse_args()

    root = repo_root()
    binary = detect_binary(root, args.binary)
    abc = detect_abc(args.abc)
    input_bench = Path(args.input).expanduser().resolve()
    genlib = (
        Path(args.genlib).expanduser().resolve()
        if args.genlib
        else (root / "satrar-circuit-v2/configs/unit_area_5in.genlib").resolve()
    )
    outdir = Path(args.outdir).expanduser().resolve()
    outdir.mkdir(parents=True, exist_ok=True)

    orig_gates, orig_dff = read_satrar_stats(binary, input_bench, abc)
    orig_inputs, orig_outputs, orig_dffs = read_bench_boundary(input_bench)
    print(
        f"[orig] {input_bench.name}: gates={orig_gates} dff={orig_dff} "
        f"pi={len(orig_inputs)} po={len(orig_outputs)}",
        flush=True,
    )

    # Step 1: ABC synthesis + unit-area technology mapping.
    recipe_list = list(ABC_RECIPES.keys()) if args.abc_recipe == "best" else [args.abc_recipe]
    abc_results = []
    for name in recipe_list:
        res = run_abc_recipe(
            abc, genlib, input_bench, name, ABC_RECIPES[name], outdir, orig_inputs, orig_outputs, orig_dffs, binary
        )
        abc_results.append(res)
        if res.get("ok"):
            print(
                f"[abc:{name}] gates={orig_gates}->{res['gates']} "
                f"(saved={orig_gates - int(res['gates'])}, {100.0*(orig_gates - int(res['gates']))/orig_gates:.2f}%) "
                f"dff={res['dff']} cec={res['cec']} abc_s={res['abc_s']:.2f}s cec_s={res['cec_s']:.2f}s",
                flush=True,
            )
        else:
            print(f"[abc:{name}] FAILED: {res.get('error')}", flush=True)

    valid_abc = [r for r in abc_results if r.get("ok")]
    if not valid_abc:
        print("ERROR: All ABC mapping recipes failed.", file=sys.stderr)
        return 1
    valid_abc.sort(key=lambda r: int(r["gates"]))
    best_abc = valid_abc[0]
    abc_bench = outdir / "abc_mapped.bench"
    shutil.copy2(Path(best_abc["bench"]), abc_bench)
    abc_gates = int(best_abc["gates"])
    print(f"[abc:winner] {best_abc['recipe']} -> gates={abc_gates} ({abc_bench})", flush=True)

    if args.abc_only:
        (outdir / "manifest.json").write_text(
            json.dumps(
                {
                    "host": platform.node(),
                    "os": platform.platform(),
                    "genlib": str(genlib),
                    "abc": str(abc),
                    "binary": str(binary),
                    "orig_gates": orig_gates,
                    "orig_dff": orig_dff,
                    "abc_winner": {k: str(v) if isinstance(v, Path) else v for k, v in best_abc.items()},
                    "abc_recipes_tried": [
                        {k: str(v) if isinstance(v, Path) else v for k, v in r.items()} for r in abc_results
                    ],
                },
                indent=2,
            ),
            encoding="utf-8",
        )
        return 0

    # Step 2: Run Stage 7 SatRAR on top of the ABC-mapped circuit.
    final_bench = outdir / "abc_then_stage7.bench"
    srar_log = outdir / "stage7_srar.log"
    srar_cmd = [
        str(binary),
        "rar_optimize",
        "--input",
        str(abc_bench),
        "--output",
        str(final_bench),
        "--alternatives",
        "both",
        "--policy",
        "lookahead2",
        "--gate-search",
        "tiered",
        "--limit-seconds",
        f"{args.limit_seconds:g}",
        "--batch1",
        "30",
        "--batch2",
        "16",
        "--width",
        "1",
        "--cec-shortlist",
        "4",
        "--seed",
        str(args.seed),
        "--rank-alternatives",
        "--adaptive-zero-lookahead",
        "--checkpoint-every",
        "50",
        "--checkpoint-interval-seconds",
        "60",
        "--step-cec" if args.step_cec else "--checkpoint-only-cec",
        "--multi-pass",
        "--compact-logs",
        "--negative-lookahead-floor",
        "-1",
        "--direct-redundancy",
        "--absorb-dominator",
        "--dual-dominator-polarity",
        "--adaptive-batch",
        "--structural-tie-break",
        "--late-deep-search",
        "--backtrack-depth",
        "4",
        "--backtrack-stall-rounds",
        "120",
        "--max-backtracks",
        "8",
    ]
    if args.stall_seconds > 0:
        srar_cmd.extend(["--stall-seconds", f"{args.stall_seconds:g}"])

    env = os.environ.copy()
    env["SATRAR_ABC_EXE"] = str(abc)
    print(f"[srar] starting Stage 7 SatRAR (limit={args.limit_seconds:g}s, stall={args.stall_seconds:g}s)...", flush=True)
    t0 = time.monotonic()
    proc = subprocess.run(srar_cmd, capture_output=True, text=True, env=env)
    srar_wall_s = time.monotonic() - t0
    srar_log.write_text(proc.stdout + "\n" + proc.stderr, encoding="utf-8")

    opt_kv: Dict[str, str] = {}
    prof_kv: Dict[str, str] = {}
    for line in (proc.stdout + "\n" + proc.stderr).splitlines():
        s = line.strip()
        if s.startswith("rar_optimize "):
            opt_kv = parse_kv(s)
        elif s.startswith("profile "):
            prof_kv = parse_kv(s)

    if proc.returncode != 0 or not final_bench.is_file():
        print(f"ERROR: SatRAR failed rc={proc.returncode}", file=sys.stderr)
        return 1

    final_gates, final_dff = read_satrar_stats(binary, final_bench, abc)
    eq_final, cec_final_s, cec_final_out = run_abc_cec(abc, input_bench, final_bench, outdir, "final")
    srar_saved = abc_gates - final_gates
    total_saved = orig_gates - final_gates
    total_pct = 100.0 * total_saved / orig_gates if orig_gates else 0.0
    print(
        f"[final] orig={orig_gates} -> abc={abc_gates} (-{orig_gates - abc_gates}) "
        f"-> stage7={final_gates} (srar_saved=-{srar_saved}, total=-{total_saved} / -{total_pct:.2f}%) "
        f"dff={final_dff} wall={srar_wall_s:.1f}s passes={prof_kv.get('passes','?')} "
        f"rollbacks={prof_kv.get('checkpoint_rollbacks','0')} "
        f"cec_orig_vs_final={'equivalent' if eq_final else 'FAILED'} ({cec_final_s:.2f}s)",
        flush=True,
    )

    row = {
        "created_at": dt.datetime.now().astimezone().isoformat(),
        "input": str(input_bench),
        "input_sha256": sha256_file(input_bench),
        "abc_recipe": best_abc["recipe"],
        "orig_gates": orig_gates,
        "abc_gates": abc_gates,
        "abc_saved": orig_gates - abc_gates,
        "abc_s": f"{best_abc['abc_s']:.3f}",
        "final_gates": final_gates,
        "srar_saved": srar_saved,
        "total_saved": total_saved,
        "total_red_pct": f"{total_pct:.2f}",
        "dff": final_dff,
        "srar_wall_s": f"{srar_wall_s:.3f}",
        "srar_status": opt_kv.get("status", ""),
        "commits": opt_kv.get("commits", "0"),
        "rounds": opt_kv.get("rounds", "0"),
        "passes": prof_kv.get("passes", "1"),
        "queries": prof_kv.get("queries", "0"),
        "zero_wrapper_committed": prof_kv.get("zero_wrapper_committed", "0"),
        "sa1_committed": prof_kv.get("sa1_committed", "0"),
        "direct_red_committed": prof_kv.get("direct_red_committed", "0"),
        "neg_gain_committed": prof_kv.get("neg_gain_committed", "0"),
        "backtracks": prof_kv.get("backtracks", "0"),
        "backtrack_wins": prof_kv.get("backtrack_wins", "0"),
        "checkpoint_rollbacks": prof_kv.get("checkpoint_rollbacks", "0"),
        "cec_orig_vs_abc": best_abc["cec"],
        "cec_orig_vs_final": "equivalent" if eq_final else "FAILED",
        "cec_final_s": f"{cec_final_s:.3f}",
        "final_sha256": sha256_file(final_bench),
        "final_bench": str(final_bench),
    }
    summary_tsv = outdir / "summary.tsv"
    with summary_tsv.open("w", encoding="utf-8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=list(row.keys()), delimiter="\t")
        writer.writeheader()
        writer.writerow(row)
    (outdir / "manifest.json").write_text(
        json.dumps(
            {
                "host": platform.node(),
                "os": platform.platform(),
                "genlib": str(genlib),
                "abc": str(abc),
                "binary": str(binary),
                "abc_recipes_tried": [
                    {k: str(v) if isinstance(v, Path) else v for k, v in r.items()} for r in abc_results
                ],
                "summary": row,
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    return 0 if eq_final else 2


if __name__ == "__main__":
    raise SystemExit(main())
