#!/usr/bin/env python3
"""Comprehensive Final Presentation Data Suite (2026-12-15):
  Phase 1 (~1m):   Post-Technology-Mapping Evaluation (4-LUT, 6-LUT, MCNC ASIC Std-Cell)
                   across b17/b18/b19 for Original, ABC Extreme, Stage 8J-DG, Stage 8J, Stage 8I.
  Phase 2 (~2h10): Same-Time Fair Baselines (Pure ABC) & Leave-One-Out Ablations
                   (w/o SatRAR, w/o E-Graph+mockturtle) on b17 (15m), b18 (25m), b19 (35m)
                   with timestamped convergence trajectories and independent golden `&cec`.
  Phase 3 (~22m):  3A: b17 3-seed statistical reproducibility (5m x 3 seeds, Mean +/- Std).
                   3B: 6-circuit multi-suite generalization (ITC99 b14/b15, ISCAS85 c3540/c7552,
                       EPFL arbiter/mem_ctrl) with 100% golden `&cec`.
"""

from __future__ import annotations

import concurrent.futures
import json
import math
import os
import re
import shutil
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "satrar-circuit-v2/scripts"))
from abc_aig_extreme_sweep import aig_to_aag
from stage8j_evolve import (
    DEEP_POLISH,
    FAST_COLLAPSE,
    FAST_KICKS,
    aag_to_aig,
    clamp_timeout,
    detect_env_meta,
    file_sha256,
    parse_ps,
    run_abc,
    run_fast_kick,
    run_rrr_transduction,
    run_satrar,
)

SATRAR_BIN = ROOT / "satrar-circuit-v2/build-macos/satrar_v2"
ABC_BIN = Path(
    os.environ.get(
        "SATRAR_ABC_EXE",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/berkeley-abc/abc",
    )
)
MT_BIN = Path(
    os.environ.get(
        "SATRAR_MOCKTURTLE_KICK",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/mockturtle_kick",
    )
)
EG_BIN = Path(
    os.environ.get(
        "SATRAR_EGRAPH_KICK",
        "/Users/ethan/.gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch/egraph_kick",
    )
)

OUT_ROOT = ROOT / "satrar-circuit-v2/results/final_report_20261215"
OUT_ROOT.mkdir(parents=True, exist_ok=True)

MCNC_GENLIB_TEXT = """GATE inv1   1 O=!a;                 PIN * INV 1 999 0.9 0.3 0.9 0.3
GATE nand2  2 O=!(a*b);             PIN * INV 1 999 1.0 0.2 1.0 0.2
GATE nand3  3 O=!(a*b*c);           PIN * INV 1 999 1.1 0.3 1.1 0.3
GATE nor2   2 O=!(a+b);             PIN * INV 1 999 1.4 0.5 1.4 0.5
GATE nor3   3 O=!(a+b+c);           PIN * INV 1 999 2.4 0.7 2.4 0.7
GATE and2   3 O=a*b;                PIN * NONINV 1 999 1.9 0.3 1.9 0.3
GATE or2    3 O=a+b;                PIN * NONINV 1 999 2.4 0.3 2.4 0.3
GATE xor2   5 O=a*!b+!a*b;          PIN * UNKNOWN 2 999 1.9 0.5 1.9 0.5
GATE xnor2  5 O=a*b+!a*!b;          PIN * UNKNOWN 2 999 2.1 0.5 2.1 0.5
GATE aoi21  3 O=!(a*b+c);           PIN * INV 1 999 1.6 0.4 1.6 0.4
GATE oai21  3 O=!((a+b)*c);         PIN * INV 1 999 1.6 0.4 1.6 0.4
GATE aoi22  4 O=!(a*b+c*d);         PIN * INV 1 999 2.0 0.4 2.0 0.4
GATE oai22  4 O=!((a+b)*(c+d));     PIN * INV 1 999 2.0 0.4 2.0 0.4
GATE zero   0 O=CONST0;
GATE one    0 O=CONST1;
"""

ABC_PURE_KICKS = [
    ("if4_sop_fx",     "&put; if -K 4 -a; sop; fx; strash; dc2; &get; &fraig; &dc2"),
    ("refactor_N15_z", "&put; refactor -N 15 -z; rewrite -z; balance; refactor -N 15 -z; dc2; &get; &fraig; &dc2"),
    ("mfs2_K4_W8_ed",  "&put; if -K 4 -a; mfs2 -W 8 -M 800 -L 120 -e -d; strash; fraig; dc2; &get; &fraig; &dc2"),
    ("dch_dc2_loop",   "&dch -f; &dc2; &resub -K 16 -N 3 -l; &dc2; &dch -f; &dc2"),
]


def parse_map_stats(clean: str) -> dict:
    res = {}
    for line in clean.splitlines():
        if "nd =" in line and "lev =" in line:
            m_nd = re.search(r"nd\s*=\s*(\d+)", line)
            m_lev = re.search(r"lev\s*=\s*(\d+)", line)
            m_area = re.search(r"area\s*=\s*([0-9.]+)", line)
            m_del = re.search(r"delay\s*=\s*([0-9.]+)", line)
            if m_nd:
                res["nodes"] = int(m_nd.group(1))
            if m_lev:
                res["lev"] = int(m_lev.group(1))
            if m_area:
                res["area"] = float(m_area.group(1))
            if m_del:
                res["delay"] = float(m_del.group(1))
    return res


def run_phase1_techmap() -> dict:
    print("\n================ PHASE 1: Post-Technology-Mapping Evaluation ================", flush=True)
    pdir = OUT_ROOT / "phase1_techmap"
    pdir.mkdir(parents=True, exist_ok=True)
    genlib = pdir / "std_mcnc.genlib"
    genlib.write_text(MCNC_GENLIB_TEXT, encoding="ascii")

    circuits = {
        "b17": {
            "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench",
            "abc_extreme": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b17_20261209/b17_abc_extreme_19701.aag",
            "stage8j_dg": ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214/b17/b17_stage8j_depth_guarded.aag",
            "stage8j_best": ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214/b17/b17_stage8j_best.aag",
            "stage8i_best": ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214/b17/b17_stage8i_best.aag",
        },
        "b18": {
            "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench",
            "abc_extreme": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b18_abc_extreme_55479.aag",
            "stage8j_dg": ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214/b18/b18_stage8j_depth_guarded.aag",
            "stage8j_best": ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214/b18/b18_stage8j_best.aag",
            "stage8i_best": ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214/b18/b18_stage8i_best.aag",
        },
        "b19": {
            "orig_bench": ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench",
            "abc_extreme": ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b19_abc_extreme_112254.aag",
            "stage8j_dg": ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214/b19/b19_stage8j_depth_guarded.aag",
            "stage8j_best": ROOT / "satrar-circuit-v2/results/stage8j_from_abc_extreme_20261214/b19/b19_stage8j_best.aag",
            "stage8i_best": ROOT / "satrar-circuit-v2/results/stage8i_dir2_dir3_20261214/b19/b19_stage8i_best.aag",
        },
    }

    out_data: dict = {}
    for cname, paths in circuits.items():
        out_data[cname] = {}
        orig_aig = pdir / f"{cname}_orig.aig"
        run_abc(ABC_BIN, f"read_bench {paths['orig_bench']}; strash; &get; &write {orig_aig}; quit", 120)

        variants = [("original", orig_aig)]
        for vname in ["abc_extreme", "stage8j_dg", "stage8j_best", "stage8i_best"]:
            vaig = pdir / f"{cname}_{vname}.aig"
            aag_to_aig(paths[vname], vaig)
            variants.append((vname, vaig))

        for vname, vaig in variants:
            _, ps_out, _ = run_abc(ABC_BIN, f"&read {vaig}; &ps; quit", 60)
            aig_and, aig_lev = parse_ps(ps_out)[-1]
            _, l4_out, _ = run_abc(ABC_BIN, f"read_aiger {vaig}; if -K 4 -a; ps; quit", 120)
            _, l6_out, _ = run_abc(ABC_BIN, f"read_aiger {vaig}; if -K 6 -a; ps; quit", 120)
            _, as_out, _ = run_abc(ABC_BIN, f"read_genlib {genlib}; read_aiger {vaig}; map -a; ps; quit", 120)
            l4 = parse_map_stats(l4_out)
            l6 = parse_map_stats(l6_out)
            asic = parse_map_stats(as_out)
            out_data[cname][vname] = {
                "aig_and": aig_and, "aig_lev": aig_lev,
                "lut4": l4.get("nodes", -1), "lut4_lev": l4.get("lev", -1),
                "lut6": l6.get("nodes", -1), "lut6_lev": l6.get("lev", -1),
                "asic_gates": asic.get("nodes", -1),
                "asic_area": asic.get("area", -1.0),
                "asic_delay": asic.get("delay", -1.0),
            }
            print(
                f"  [{cname} {vname:12s}] AIG={aig_and:6d}@{aig_lev:3d} | "
                f"LUT4={l4.get('nodes',-1):5d}@{l4.get('lev',-1):2d} | "
                f"LUT6={l6.get('nodes',-1):5d}@{l6.get('lev',-1):2d} | "
                f"ASIC area={asic.get('area',-1):9.1f} gates={asic.get('nodes',-1):6d} delay={asic.get('delay',-1):6.1f}",
                flush=True,
            )
        for _, vaig in variants:
            vaig.unlink(missing_ok=True)

    (OUT_ROOT / "phase1_techmap.json").write_text(json.dumps(out_data, indent=2), encoding="utf-8")
    return out_data


def run_ablation_variant(
    cname: str, orig_bench: Path, start_aag: Path, variant: str, budget_s: int,
    rrr_cap_s: int, srar_cap_s: int, rrr_K: int, rrr_L: int, final_reserve_s: int, seed_base: int = 1,
) -> dict:
    """Runs one controlled ablation variant from exact same start_aag and budget_s:
       - `pure_abc`: ONLY official ABC (&rrr -Z 1, &rrr2, ABC kicks, DEEP_POLISH). NO SatRAR, NO mockturtle, NO E-Graph, NO Choice.
       - `no_satrar`: Full Stage 8J (&rrr, mockturtle, E-Graph, ABC kicks, SHA-256 Choice) WITHOUT SatRAR.
       - `no_mt_eg`: Full Stage 8J (&rrr, ABC kicks, SatRAR, SHA-256 Choice) WITHOUT mockturtle & E-Graph.
       - `full`: Full Stage 8J (used for 3-seed reproducibility).
    """
    adir = OUT_ROOT / "phase2_ablation" / f"{cname}_{variant}_s{seed_base}"
    adir.mkdir(parents=True, exist_ok=True)

    orig_aig = adir / "orig_golden.aig"
    run_abc(ABC_BIN, f"read_bench {orig_bench}; strash; &get; &write {orig_aig}; quit", 180)

    best_aag = adir / f"{cname}_{variant}_best.aag"
    best_aig = adir / f"{cname}_{variant}_best.aig"
    shutil.copy2(start_aag, best_aag)
    aag_to_aig(best_aag, best_aig)
    _, iout, _ = run_abc(ABC_BIN, f"&read {best_aig}; &ps; &cec {orig_aig} {best_aig}; quit", 180)
    assert "Networks are equivalent." in iout
    start_and, start_lev = parse_ps(iout)[-1]
    best_and, best_lev = start_and, start_lev

    t_start = time.monotonic()
    deadline = t_start + budget_s
    trajectory = [{"t_s": 0.0, "and": start_and, "lev": start_lev, "gen": 0}]
    archive = [("init", "init", best_aig, best_and, file_sha256(best_aig))]
    rrr_variants = ["deepsyn_Y2", "multi_X1", "transtoch_Y1", "rrr2_X5_Y2"]
    gen = 0

    print(
        f"\n--- [ABLATION {cname} | {variant} | seed={seed_base} | budget={budget_s}s | start={start_and}@{start_lev}] ---",
        flush=True,
    )

    while True:
        rem = deadline - time.monotonic()
        if rem <= final_reserve_s + 40:
            break
        gen += 1
        gdir = adir / f"gen{gen:02d}"
        gdir.mkdir(parents=True, exist_ok=True)
        gen_base_aig = gdir / "gen_base.aig"
        gen_base_aag = gdir / "gen_base.aag"
        shutil.copy2(best_aig, gen_base_aig)
        shutil.copy2(best_aag, gen_base_aag)
        gen_start_and = best_and
        gen_pool = [("base", f"g{gen}_base", gen_base_aig, gen_start_and, file_sha256(gen_base_aig))]

        # Step 1: Transduction (&rrr -Z 1 / &rrr2)
        rrr_var = rrr_variants[(gen - 1) % len(rrr_variants)]
        r_cap = int(min(rrr_cap_s, max(25, rem - final_reserve_s - 50)))
        rdir = gdir / f"rrr_{rrr_var}"
        rres = run_rrr_transduction(
            ABC_BIN, gen_base_aig, gen_base_aag, rdir, rrr_var,
            seed=seed_base * 1000 + gen * 37 + 11, z_part=1,
            cap_s=r_cap, K=rrr_K, L=rrr_L,
            max_wall_s=clamp_timeout(deadline, r_cap + 55, final_reserve_s),
        )
        if rres["ok"]:
            if rres["and"] < best_and:
                best_and, best_lev = rres["and"], rres["lev"]
                shutil.copy2(rres["aag"], best_aag)
                shutil.copy2(rres["aig"], best_aig)
            gen_pool.append((f"rrr_{rrr_var}", f"g{gen}_rrr", rres["aig"], rres["and"], rres["sha256"]))

            # SatRAR harvest on &rrr output (only in `no_mt_eg` and `full`)
            if variant in ("no_mt_eg", "full"):
                rem2 = deadline - time.monotonic()
                if rem2 > final_reserve_s + 25:
                    s_aag = rdir / "02_srar.aag"
                    s_aig = rdir / "02_srar.aig"
                    p_aig = rdir / "03_pol.aig"
                    p_aag = rdir / "03_pol.aag"
                    s_lim = int(min(srar_cap_s, max(12, rem2 - final_reserve_s - 20)))
                    run_satrar(SATRAR_BIN, ABC_BIN, rres["aag"], s_aag, seed_base * 1000 + gen * 100 + 3, s_lim, "stall_lookahead", 16, 8)
                    aag_to_aig(s_aag if s_aag.is_file() else rres["aag"], s_aig)
                    _, pout, _ = run_abc(ABC_BIN, f"&read {s_aig}; &ps; {DEEP_POLISH}; &ps; &write {p_aig}; &cec {gen_base_aig} {p_aig}; quit", clamp_timeout(deadline, 180, final_reserve_s))
                    pps = parse_ps(pout)
                    if "Networks are equivalent." in pout and p_aig.is_file() and pps:
                        aig_to_aag(p_aig, p_aag)
                        gen_pool.append((f"rrr_{rrr_var}_srar", f"g{gen}_rrr_srar", p_aig, pps[-1][0], file_sha256(p_aig)))
                        if pps[-1][0] < best_and:
                            best_and, best_lev = pps[-1]
                            shutil.copy2(p_aag, best_aag)
                            shutil.copy2(p_aig, best_aig)

        # Step 2: Kicks
        rem = deadline - time.monotonic()
        if rem > final_reserve_s + 35:
            k_base_aig = gdir / "k_base.aig"
            k_base_aag = gdir / "k_base.aag"
            shutil.copy2(best_aig, k_base_aig)
            shutil.copy2(best_aag, k_base_aag)
            k_to = clamp_timeout(deadline, 65, final_reserve_s + 15)

            if variant == "pure_abc":
                # Pure ABC kicks (all 4 ABC operators in parallel + DEEP_POLISH on best kick)
                arms = [{"name": n, "kind": "abc", "cmd": c} for n, c in ABC_PURE_KICKS]
                k_res = []
                with concurrent.futures.ThreadPoolExecutor(max_workers=len(arms)) as ex:
                    for fut in [ex.submit(run_fast_kick, ABC_BIN, None, None, k_base_aig, k_base_aag, best_and, a, gdir / f"k_{a['name']}", k_to) for a in arms]:
                        k_res.append(fut.result())
                valid_k = sorted([r for r in k_res if r["ok"]], key=lambda x: x["col_and"])
                for r in valid_k[:2]:
                    p_aig = gdir / f"k_{r['name']}" / "03_pol.aig"
                    p_aag = gdir / f"k_{r['name']}" / "03_pol.aag"
                    _, pout, _ = run_abc(ABC_BIN, f"&read {r['col_aig']}; &ps; {DEEP_POLISH}; &ps; &write {p_aig}; &cec {k_base_aig} {p_aig}; quit", clamp_timeout(deadline, 150, final_reserve_s))
                    pps = parse_ps(pout)
                    if "Networks are equivalent." in pout and p_aig.is_file() and pps and pps[-1][0] < best_and:
                        best_and, best_lev = pps[-1]
                        aig_to_aag(p_aig, p_aag)
                        shutil.copy2(p_aag, best_aag)
                        shutil.copy2(p_aig, best_aig)
            else:
                # Stage 8J kicks (`no_mt_eg` drops mockturtle & egraph; `no_satrar` & `full` keep all 5)
                arms = [a for a in FAST_KICKS if (variant != "no_mt_eg" or a["kind"] == "abc")]
                if variant == "no_mt_eg":
                    arms.append({"name": "mfs2_K4_W8_ed", "kind": "abc", "cmd": "&put; if -K 4 -a; mfs2 -W 8 -M 800 -L 120 -e -d; strash; fraig; dc2; &get; &fraig; &dc2"})
                k_res = []
                with concurrent.futures.ThreadPoolExecutor(max_workers=len(arms)) as ex:
                    for fut in [ex.submit(run_fast_kick, ABC_BIN, MT_BIN, EG_BIN, k_base_aig, k_base_aag, best_and, a, gdir / f"k_{a['name']}", k_to) for a in arms]:
                        k_res.append(fut.result())
                valid_k = sorted([r for r in k_res if r["ok"]], key=lambda x: x["col_and"])
                for r in valid_k:
                    if r["col_and"] <= int(best_and * 1.015):
                        gen_pool.append((r["name"], f"g{gen}_{r['name']}_col", r["col_aig"], r["col_and"], r["sha256"]))
                    if r["col_and"] < best_and:
                        best_and, best_lev = r["col_and"], r["col_lev"]
                        shutil.copy2(r["col_aag"], best_aag)
                        shutil.copy2(r["col_aig"], best_aig)

                for ridx, kr in enumerate(valid_k[:2], 1):
                    rem2 = deadline - time.monotonic()
                    if rem2 <= final_reserve_s + 25:
                        break
                    kdir = gdir / f"k_{kr['name']}"
                    p_aig = kdir / "03_pol.aig"
                    p_aag = kdir / "03_pol.aag"
                    in_for_pol = kr["col_aig"]
                    if variant in ("no_mt_eg", "full"):
                        s_aag = kdir / "02_srar.aag"
                        s_aig = kdir / "02_srar.aig"
                        s_lim = int(min(srar_cap_s, max(12, rem2 - final_reserve_s - 20)))
                        run_satrar(SATRAR_BIN, ABC_BIN, kr["col_aag"], s_aag, seed_base * 1000 + gen * 100 + ridx * 23, s_lim, "stall_lookahead", 16, 8)
                        aag_to_aig(s_aag if s_aag.is_file() else kr["col_aag"], s_aig)
                        in_for_pol = s_aig
                    _, pout, _ = run_abc(ABC_BIN, f"&read {in_for_pol}; &ps; {DEEP_POLISH}; &ps; &write {p_aig}; &cec {k_base_aig} {p_aig}; quit", clamp_timeout(deadline, 180, final_reserve_s))
                    pps = parse_ps(pout)
                    if "Networks are equivalent." in pout and p_aig.is_file() and pps:
                        aig_to_aag(p_aig, p_aag)
                        gen_pool.append((kr["name"], f"g{gen}_{kr['name']}_pol", p_aig, pps[-1][0], file_sha256(p_aig)))
                        if pps[-1][0] < best_and:
                            best_and, best_lev = pps[-1]
                            shutil.copy2(p_aag, best_aag)
                            shutil.copy2(p_aig, best_aig)

        # Step 3: SHA-256 Deduplicated Choice Network (all variants EXCEPT `pure_abc`)
        rem = deadline - time.monotonic()
        if variant != "pure_abc" and rem > final_reserve_s + 30:
            cand_pool = [x for x in (list(gen_pool) + [a for a in archive if a[2].is_file()]) if x[2].is_file() and x[3] <= int(best_and * 1.012)]
            cand_pool.sort(key=lambda x: x[3])
            bsha = file_sha256(best_aig)
            chosen = [("best", f"g{gen}_best", best_aig, best_and, bsha)]
            seen_h = {bsha}
            seen_f: set[str] = set()
            for fam, tag, pp, pa, ps_h in cand_pool:
                if len(chosen) >= 6:
                    break
                if ps_h in seen_h:
                    continue
                if fam in seen_f and len(chosen) >= 4:
                    continue
                chosen.append((fam, tag, pp, pa, ps_h))
                seen_h.add(ps_h)
                seen_f.add(fam)
            if len(chosen) >= 2:
                best_p = min(x[3] for x in chosen)
                csub = gdir / "choice"
                csub.mkdir(parents=True, exist_ok=True)
                stores = "; ".join(f"read_aiger {p}; fraig_store" for _, _, p, _, _ in chosen)
                b_ch_and, b_ch_lev, b_ch_aig = 10**9, -1, None
                for ename, ecmd in [
                    ("if4_a",    f"fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                    ("if4_mfs2", f"fraig_restore; if -K 4 -a; mfs2 -W 4 -M 500 -e -d; strash; fraig; dc2; &get; {DEEP_POLISH}"),
                ]:
                    eaig = csub / f"01_{ename}.aig"
                    _, cout, _ = run_abc(ABC_BIN, f"{stores}; {ecmd}; &ps; &write {eaig}; &cec {gen_base_aig} {eaig}; quit", clamp_timeout(deadline, 180, final_reserve_s))
                    cps = parse_ps(cout)
                    if "Networks are equivalent." in cout and eaig.is_file() and cps and cps[-1][0] < b_ch_and:
                        b_ch_and, b_ch_lev, b_ch_aig = cps[-1][0], cps[-1][1], eaig
                if b_ch_aig is not None and b_ch_and <= best_p:
                    ch_aag = csub / "01_ch.aag"
                    aig_to_aag(b_ch_aig, ch_aag)
                    if b_ch_and < best_and:
                        best_and, best_lev = b_ch_and, b_ch_lev
                        shutil.copy2(ch_aag, best_aag)
                        shutil.copy2(b_ch_aig, best_aig)
                    if variant in ("no_mt_eg", "full"):
                        rem2 = deadline - time.monotonic()
                        if rem2 > final_reserve_s + 20:
                            cs_aag = csub / "02_srar.aag"
                            cs_aig = csub / "02_srar.aig"
                            cp_aig = csub / "03_pol.aig"
                            cp_aag = csub / "03_pol.aag"
                            s_lim = int(min(srar_cap_s, max(12, rem2 - final_reserve_s - 15)))
                            run_satrar(SATRAR_BIN, ABC_BIN, ch_aag, cs_aag, seed_base * 1000 + gen * 100 + 77, s_lim, "stall_lookahead", 16, 8)
                            aag_to_aig(cs_aag if cs_aag.is_file() else ch_aag, cs_aig)
                            _, pout, _ = run_abc(ABC_BIN, f"&read {cs_aig}; &ps; {DEEP_POLISH}; &ps; &write {cp_aig}; &cec {gen_base_aig} {cp_aig}; quit", clamp_timeout(deadline, 180, final_reserve_s))
                            pps = parse_ps(pout)
                            if "Networks are equivalent." in pout and cp_aig.is_file() and pps:
                                aig_to_aag(cp_aig, cp_aag)
                                archive.append(("choice", f"g{gen}_ch", cp_aig, pps[-1][0], file_sha256(cp_aig)))
                                if pps[-1][0] < best_and:
                                    best_and, best_lev = pps[-1]
                                    shutil.copy2(cp_aag, best_aag)
                                    shutil.copy2(cp_aig, best_aig)

        for fam, tag, pp, pa, ph in gen_pool:
            if pp.is_file() and pp != gen_base_aig:
                archive.append((fam, tag, pp, pa, ph))
        dedup = {}
        for item in sorted(archive, key=lambda x: x[3]):
            if item[4] not in dedup:
                dedup[item[4]] = item
        archive = list(dedup.values())[:6]

        el = round(time.monotonic() - t_start, 2)
        trajectory.append({"t_s": el, "and": best_and, "lev": best_lev, "gen": gen})
        print(f"  [{cname} {variant:10s} g{gen:02d}] t={el:6.1f}s | {gen_start_and} -> {best_and} (lev={best_lev}, total={best_and-start_and:+d})", flush=True)

    # Final independent golden &cec vs original .bench!
    fin_aig = adir / "final_verify.aig"
    aag_to_aig(best_aag, fin_aig)
    _, fout, fcec_s = run_abc(ABC_BIN, f"&cec {orig_aig} {fin_aig}; &read {fin_aig}; &ps; quit", 300)
    cec_ok = "Networks are equivalent." in fout
    fps = parse_ps(fout)
    if fps:
        best_and, best_lev = fps[-1]
    for tmp in [fin_aig, orig_aig]:
        tmp.unlink(missing_ok=True)

    wall_s = round(time.monotonic() - t_start, 2)
    rec = {
        "circuit": cname, "variant": variant, "seed": seed_base,
        "start_and": start_and, "start_lev": start_lev,
        "best_and": best_and, "best_lev": best_lev,
        "delta_vs_start": best_and - start_and,
        "budget_s": budget_s, "elapsed_s": wall_s,
        "final_cec_ok": cec_ok, "final_cec_s": round(fcec_s, 2),
        "best_aag": str(best_aag), "trajectory": trajectory,
    }
    print(f"=== DONE [{cname} {variant} s{seed_base}] {start_and} -> {best_and} (delta={best_and-start_and:+d}, lev={best_lev}, {wall_s}s) CEC={cec_ok} ===", flush=True)
    return rec


def run_phase2_ablations() -> list[dict]:
    print("\n================ PHASE 2: Same-Time Fair Baselines & Leave-One-Out Ablations ================", flush=True)
    b17_b = ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench"
    b18_b = ROOT / "satrar-cpp/benchmarks/inputs/itc99/b18.bench"
    b19_b = ROOT / "satrar-cpp/benchmarks/inputs/itc99/b19.bench"
    b17_s = ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b17_20261209/b17_abc_extreme_19701.aag"
    b18_s = ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b18_abc_extreme_55479.aag"
    b19_s = ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b18_b19_5m_20261209/b19_abc_extreme_112254.aag"

    jobs = [
        ("b17", b17_b, b17_s, "pure_abc",  900, 55, 35, 2500, 500, 30),
        ("b17", b17_b, b17_s, "no_satrar", 900, 55, 35, 2500, 500, 30),
        ("b17", b17_b, b17_s, "no_mt_eg",  900, 55, 35, 2500, 500, 30),
        ("b18", b18_b, b18_s, "pure_abc",  1500, 90, 55, 3500, 700, 60),
        ("b18", b18_b, b18_s, "no_satrar", 1500, 90, 55, 3500, 700, 60),
        ("b19", b19_b, b19_s, "pure_abc",  2100, 115, 75, 4000, 800, 140),
    ]
    results = []
    for args in jobs:
        rec = run_ablation_variant(*args, seed_base=1)
        results.append(rec)
        (OUT_ROOT / "phase2_ablation.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    return results


def run_phase3a_seeds() -> dict:
    print("\n================ PHASE 3A: b17 3-Seed Statistical Reproducibility (5m x 3 seeds) ================", flush=True)
    b17_b = ROOT / "satrar-cpp/benchmarks/inputs/itc99/b17.bench"
    b17_s = ROOT / "satrar-circuit-v2/results/stage8_abc_aig_extreme_b17_20261209/b17_abc_extreme_19701.aag"
    runs = []
    for s in [1, 2, 3]:
        rec = run_ablation_variant("b17", b17_b, b17_s, "full", 300, 45, 25, 2500, 500, 20, seed_base=s)
        runs.append(rec)
    bests = [r["best_and"] for r in runs]
    deltas = [r["start_and"] - r["best_and"] for r in runs]
    summary = {
        "circuit": "b17", "budget_s": 300, "seeds": [1, 2, 3],
        "best_ands": bests, "deltas": deltas,
        "mean_best_and": round(statistics.mean(bests), 2),
        "std_best_and": round(statistics.stdev(bests), 2),
        "mean_saved": round(statistics.mean(deltas), 2),
        "std_saved": round(statistics.stdev(deltas), 2),
        "all_cec_ok": all(r["final_cec_ok"] for r in runs),
        "runs": runs,
    }
    print(f"  3-SEED b17 (5m): best={bests} -> mean={summary['mean_best_and']} +/- {summary['std_best_and']} (saved {summary['mean_saved']} +/- {summary['std_saved']})", flush=True)
    (OUT_ROOT / "phase3a_seeds.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    return summary


def run_phase3b_generalization() -> list[dict]:
    print("\n================ PHASE 3B: 6-Circuit Multi-Suite Generalization (ITC99 + ISCAS85 + EPFL) ================", flush=True)
    gdir = OUT_ROOT / "phase3b_generalization"
    gdir.mkdir(parents=True, exist_ok=True)
    suite = [
        ("b14",      "ITC99",   ROOT / "satrar-cpp/benchmarks/inputs/itc99/b14.bench"),
        ("b15",      "ITC99",   ROOT / "satrar-cpp/benchmarks/inputs/itc99/b15.bench"),
        ("c3540",    "ISCAS85", ROOT / "satrar-cpp/benchmarks/inputs/iscas85/c3540.bench"),
        ("c7552",    "ISCAS85", ROOT / "satrar-cpp/benchmarks/inputs/iscas85/c7552.bench"),
        ("arbiter",  "EPFL",    ROOT / "satrar-cpp/benchmarks/inputs/epfl-random_control/arbiter.aag"),
        ("mem_ctrl", "EPFL",    ROOT / "satrar-cpp/benchmarks/inputs/epfl-random_control/mem_ctrl.aag"),
    ]
    rows = []
    for name, fam, path in suite:
        cdir = gdir / name
        cdir.mkdir(parents=True, exist_ok=True)
        orig_aig = cdir / "orig.aig"
        if path.suffix == ".bench":
            _, oout, _ = run_abc(ABC_BIN, f"read_bench {path}; strash; &get; &ps; &write {orig_aig}; quit", 120)
        else:
            aag_to_aig(path, orig_aig)
            _, oout, _ = run_abc(ABC_BIN, f"&read {orig_aig}; &ps; quit", 60)
        orig_and, orig_lev = parse_ps(oout)[-1]

        # Strong pure-ABC baseline (~20-30s)
        abc_aig = cdir / "abc_strong.aig"
        abc_aag = cdir / "abc_strong.aag"
        _, aout, abc_s = run_abc(
            ABC_BIN,
            f"&read {orig_aig}; &ps; &syn2; {DEEP_POLISH}; &put; if -K 4 -a; sop; fx; strash; dc2; &get; "
            f"&rrr2 -X 5 -Y 2 -M -1 -e -T 20; {DEEP_POLISH}; &ps; &write {abc_aig}; &cec {orig_aig} {abc_aig}; quit",
            90,
        )
        assert "Networks are equivalent." in aout
        abc_and, abc_lev = parse_ps(aout)[-1]
        aig_to_aag(abc_aig, abc_aag)

        # Stage 8J compact 60s push on top of strong ABC baseline (mockturtle + E-Graph + SatRAR + Choice + &rrr)
        best_aig = cdir / "stage8j.aig"
        best_aag = cdir / "stage8j.aag"
        shutil.copy2(abc_aig, best_aig)
        shutil.copy2(abc_aag, best_aag)
        best_and, best_lev = abc_and, abc_lev
        t0 = time.monotonic()

        # Parallel kicks (E-Graph + mockturtle win_exact/xag + ABC kicks)
        k_res = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(FAST_KICKS)) as ex:
            for fut in [ex.submit(run_fast_kick, ABC_BIN, MT_BIN, EG_BIN, best_aig, best_aag, best_and, a, cdir / f"k_{a['name']}", 30) for a in FAST_KICKS]:
                k_res.append(fut.result())
        valid_k = sorted([r for r in k_res if r["ok"]], key=lambda x: x["col_and"])
        pool = [("abc", best_aig, best_and, file_sha256(best_aig))]
        for r in valid_k:
            pool.append((r["name"], r["col_aig"], r["col_and"], r["sha256"]))
            if r["col_and"] < best_and:
                best_and, best_lev = r["col_and"], r["col_lev"]
                shutil.copy2(r["col_aag"], best_aag)
                shutil.copy2(r["col_aig"], best_aig)

        # SatRAR (20s) + polish on Top-1 kick
        if valid_k:
            s_aag = cdir / "02_srar.aag"
            s_aig = cdir / "02_srar.aig"
            p_aig = cdir / "03_pol.aig"
            p_aag = cdir / "03_pol.aag"
            run_satrar(SATRAR_BIN, ABC_BIN, valid_k[0]["col_aag"], s_aag, 1, 20, "stall_lookahead", 16, 8)
            aag_to_aig(s_aag if s_aag.is_file() else valid_k[0]["col_aag"], s_aig)
            _, pout, _ = run_abc(ABC_BIN, f"&read {s_aig}; &ps; {DEEP_POLISH}; &ps; &write {p_aig}; &cec {orig_aig} {p_aig}; quit", 60)
            pps = parse_ps(pout)
            if "Networks are equivalent." in pout and p_aig.is_file() and pps:
                aig_to_aag(p_aig, p_aag)
                pool.append(("srar", p_aig, pps[-1][0], file_sha256(p_aig)))
                if pps[-1][0] < best_and:
                    best_and, best_lev = pps[-1]
                    shutil.copy2(p_aag, best_aag)
                    shutil.copy2(p_aig, best_aig)

        # SHA-256 Choice + &rrr2 (15s) + SatRAR (15s) + polish
        seen_h: set[str] = set()
        uniq_p = []
        for tag, pp, pa, ph in sorted(pool, key=lambda x: x[2]):
            if ph not in seen_h and len(uniq_p) < 5:
                seen_h.add(ph)
                uniq_p.append(pp)
        if len(uniq_p) >= 2:
            stores = "; ".join(f"read_aiger {p}; fraig_store" for p in uniq_p)
            ch_aig = cdir / "04_choice.aig"
            ch_aag = cdir / "04_choice.aag"
            _, cout, _ = run_abc(ABC_BIN, f"{stores}; fraig_restore; if -K 4 -a; strash; fraig; dc2; &get; {DEEP_POLISH}; &ps; &write {ch_aig}; &cec {orig_aig} {ch_aig}; quit", 60)
            cps = parse_ps(cout)
            if "Networks are equivalent." in cout and ch_aig.is_file() and cps and cps[-1][0] < best_and:
                best_and, best_lev = cps[-1]
                aig_to_aag(ch_aig, ch_aag)
                shutil.copy2(ch_aag, best_aag)
                shutil.copy2(ch_aig, best_aig)

        # Final &rrr2 (15s) + SatRAR (15s) + polish
        r_aig = cdir / "05_rrr2.aig"
        r_aag = cdir / "05_rrr2.aag"
        _, rout, _ = run_abc(ABC_BIN, f"&read {best_aig}; &ps; &rrr2 -X 5 -Y 2 -M -1 -e -T 15; {DEEP_POLISH}; &ps; &write {r_aig}; &cec {orig_aig} {r_aig}; quit", 60)
        rps = parse_ps(rout)
        if "Networks are equivalent." in rout and r_aig.is_file() and rps and rps[-1][0] <= best_and:
            aig_to_aag(r_aig, r_aag)
            s2_aag = cdir / "06_srar.aag"
            s2_aig = cdir / "06_srar.aig"
            p2_aig = cdir / "07_pol.aig"
            p2_aag = cdir / "07_pol.aag"
            run_satrar(SATRAR_BIN, ABC_BIN, r_aag, s2_aag, 7, 15, "stall_lookahead", 16, 8)
            aag_to_aig(s2_aag if s2_aag.is_file() else r_aag, s2_aig)
            _, p2out, _ = run_abc(ABC_BIN, f"&read {s2_aig}; &ps; {DEEP_POLISH}; &ps; &write {p2_aig}; &cec {orig_aig} {p2_aig}; quit", 60)
            p2ps = parse_ps(p2out)
            if "Networks are equivalent." in p2out and p2_aig.is_file() and p2ps and p2ps[-1][0] < best_and:
                best_and, best_lev = p2ps[-1]
                aig_to_aag(p2_aig, p2_aag)
                shutil.copy2(p2_aag, best_aag)
                shutil.copy2(p2_aig, best_aig)

        # Independent final golden &cec
        _, fout, _ = run_abc(ABC_BIN, f"&cec {orig_aig} {best_aig}; &read {best_aig}; &ps; quit", 120)
        cec_ok = "Networks are equivalent." in fout
        wall = round(time.monotonic() - t0, 1)
        row = {
            "circuit": name, "suite": fam,
            "orig_and": orig_and, "orig_lev": orig_lev,
            "abc_and": abc_and, "abc_lev": abc_lev,
            "stage8j_and": best_and, "stage8j_lev": best_lev,
            "delta_vs_abc": best_and - abc_and,
            "pct_vs_orig": round(100.0 * (orig_and - best_and) / max(1, orig_and), 2),
            "pct_extra_vs_abc": round(100.0 * (abc_and - best_and) / max(1, abc_and), 2),
            "wall_s": wall, "cec_ok": cec_ok,
        }
        rows.append(row)
        print(
            f"  [{fam:7s} {name:8s}] orig={orig_and:6d} -> abc={abc_and:5d} -> Stage8J={best_and:5d} "
            f"(vs_abc={best_and-abc_and:+d} / -{row['pct_extra_vs_abc']:.2f}%, vs_orig=-{row['pct_vs_orig']:.2f}%, {wall}s) CEC={cec_ok}",
            flush=True,
        )
        (OUT_ROOT / "phase3b_generalization.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
    return rows


def main() -> int:
    meta = detect_env_meta(ABC_BIN)
    (OUT_ROOT / "meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    p1 = run_phase1_techmap()
    p3b = run_phase3b_generalization()
    p3a = run_phase3a_seeds()
    p2 = run_phase2_ablations()
    all_ok = (
        all(r["cec_ok"] for r in p3b)
        and p3a["all_cec_ok"]
        and all(r["final_cec_ok"] for r in p2)
    )
    print(f"\nALL PHASES (1, 3B, 3A, 2) COMPLETED! ALL_CEC_OK={all_ok}", flush=True)
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
