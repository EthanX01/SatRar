#!/usr/bin/env python3
"""Stage 9X v2 Extreme Compression Sprint (Auto-Scaled for b17 / b18 / b19):
  - Size-aware workers, timeouts, parent limits, and Choice views
  - Tight <= +2.5% Multi-Depth Archive (Leader + Shallowest + Deepest + Escape + Recent Diverse)
  - Perturb-then-DeepSyn/SUPER Donors (ODC-g/a + fx6/fx8 + resub16_zero + ref15 + Mockturtle + E-Graph)
  - True Multi-K Choice Fusion (K2_A4, K3_A4, K4_A4, K4_F3 — NO choice-wiping dch before if!)
  - Gate-Native SatRAR Burst (threads=8, hotspot dump)
  - SAT-Guided & Shifted-Topo Convex Window LNS (each improved window stitched independently against
    base_aag -> verified -> ALL stitched outputs fed into tight Choice bank, best polished!)
  - 100% fail-closed official UC Berkeley ABC `&cec` on every donor, fusion, window, and final output.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys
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

# Full SUPER collapse combining GIA &fraig/&dc2/&dc3/&resub with Ntk resub -K 12 -N 3 -F 2
SUPER = (
    "&fraig -C 2000; &dc2; &dc3; &put; resub -K 12 -N 3 -F 2; &get; &dc2; "
    "&resub -K 16 -N 3 -l; &dc2; &dch -f; &dc2; &resub -K 16 -N 3 -l; &dc2"
)

ALL_CHOICE_VIEWS = [
    ("K2_A4", f"fraig_restore; if -K 2 -a -A 4; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K3_A4", f"fraig_restore; if -K 3 -a -A 4; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K4_F3", f"fraig_restore; if -K 4 -a -F 3; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K4_A4", f"fraig_restore; if -K 4 -a -A 4; strash; fraig -C 2000; dc2; &get; {SUPER}"),
    ("K3_A2", f"fraig_restore; if -K 3 -a -A 2; strash; fraig -C 2000; dc2; &get; {SUPER}"),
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


def size_profile(n_ands: int) -> dict:
    if n_ands >= 75000:  # b19-class (100k+)
        return dict(
            max_workers=4, max_parents=8, n_views=3,
            donor_timeout=240, choice_timeout=260, ext_timeout=110, cec_timeout=240, final_cec_timeout=480,
            win_size=12000, max_wins=5, win_every=1, srar_lim=22, ds_t=30,
        )
    if n_ands >= 30000:  # b18-class (45k-75k)
        return dict(
            max_workers=6, max_parents=12, n_views=4,
            donor_timeout=150, choice_timeout=160, ext_timeout=75, cec_timeout=150, final_cec_timeout=300,
            win_size=10000, max_wins=4, win_every=1, srar_lim=18, ds_t=26,
        )
    return dict(  # b17-class (<30k)
        max_workers=8, max_parents=18, n_views=5,
        donor_timeout=85, choice_timeout=90, ext_timeout=45, cec_timeout=90, final_cec_timeout=180,
        win_size=4500, max_wins=4, win_every=2, srar_lim=14, ds_t=22,
    )


def run_window_lns(
    aig_window_bin: Path,
    abc_bin: Path,
    base_aag: Path,
    base_aig: Path,
    hotspots_tsv: Path | None,
    wdir: Path,
    wave: int,
    seed: int,
    target_size: int,
    max_wins: int,
    cec_timeout: int,
    deadline: float,
) -> tuple[list[tuple[Path, int, int, str]], str]:
    """Extract convex windows (SAT-guided or shifted topo), locally optimize each in parallel,
    stitch EACH improved window cleanly against base_aag, verify &cec, and return all verified stitched circuits."""
    ldir = wdir / "win_lns"
    ldir.mkdir(exist_ok=True)
    use_sat = (hotspots_tsv is not None and hotspots_tsv.is_file() and hotspots_tsv.stat().st_size > 100 and wave % 2 == 1)
    mode = "sat-guided" if use_sat else "topo"
    shift = 0.5 if (not use_sat and wave % 4 == 0) else 0.0
    cmd = [
        str(aig_window_bin), "extract",
        "--input", str(base_aag),
        "--out-dir", str(ldir),
        "--mode", mode,
        "--window-size", str(target_size),
        "--max-windows", str(max_wins),
        "--shift", str(shift),
    ]
    if use_sat:
        cmd += ["--scores", str(hotspots_tsv)]
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    if p.returncode != 0 or not p.stdout.strip():
        return [], f"extract_fail({mode})"
    try:
        manifest = json.loads(p.stdout)
    except Exception:
        return [], f"json_fail({mode})"
    wins = manifest.get("windows", [])
    if not wins:
        return [], "no_windows"

    def _opt_win(w: dict) -> tuple[int, Path | None, int, int, str]:
        wid = int(w["index"])
        w_aag = Path(w["aag"])
        w_manifest = str(w["manifest"])
        orig_n = int(w["num_ands"])
        w_in_aig = ldir / f"w{wid:02d}_in.aig"
        w_opt_aig = ldir / f"w{wid:02d}_opt.aig"
        w_opt_aag = ldir / f"w{wid:02d}_opt.aag"
        aag_to_aig(w_aag, w_in_aig)
        wseed = (seed * 19 + wave * 37 + wid * 13) % 97 + 1
        rem = max(15, int(deadline - time.monotonic() - 45))
        t_cap = min(55, rem)
        # Fast deep local opt inside the convex window (~4.5k-12k nodes)
        abc_script = (
            f"&read {w_in_aig}; "
            f"&deepsyn -T 12 -I 1 -J 100 -t -S {wseed}; "
            f"&rrr2 -X 5 -Y 2 -M -1 -e -T 10; "
            f"{SUPER}; &ps; &write {w_opt_aig}; &cec {w_in_aig} {w_opt_aig}; quit"
        )
        _, out, _ = run_abc(abc_bin, abc_script, timeout=t_cap)
        ps = parse_ps(out)
        if "Networks are equivalent." in out and w_opt_aig.is_file() and ps and ps[-1][0] < orig_n:
            aig_to_aag(w_opt_aig, w_opt_aag)
            return wid, w_opt_aag, orig_n, ps[-1][0], w_manifest
        return wid, None, orig_n, orig_n, w_manifest

    improved = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(4, len(wins))) as ex:
        for wid, opt_aag, on, nn, wman in ex.map(_opt_win, wins):
            if opt_aag is not None and nn < on:
                improved.append((wid, opt_aag, on - nn, wman))
    if not improved:
        return [], f"{mode}:0/{len(wins)}_improved"

    improved.sort(key=lambda x: -x[2])

    # Stitch each improved window independently against base_aag (guaranteed exact node ID match!)
    def _stitch_and_pol(item):
        wid, opt_aag, loc_gain, wman = item
        st_aag = ldir / f"stitched_w{wid:02d}.aag"
        st_aig = ldir / f"stitched_w{wid:02d}.aig"
        pol_aig = ldir / f"stitched_w{wid:02d}_pol.aig"
        sp = subprocess.run(
            [str(aig_window_bin), "stitch", "--global", str(base_aag), "--manifest", wman,
             "--opt-win", str(opt_aag), "--output", str(st_aag)],
            capture_output=True, text=True, timeout=45,
        )
        if sp.returncode != 0 or not st_aag.is_file():
            return None
        aag_to_aig(st_aag, st_aig)
        t_cap = max(30, min(cec_timeout, int(deadline - time.monotonic() - 25)))
        _, pout, _ = run_abc(
            abc_bin,
            f"&read {st_aig}; {SUPER}; &ps; &write {pol_aig}; &cec {base_aig} {pol_aig}; quit",
            timeout=t_cap,
        )
        pps = parse_ps(pout)
        if "Networks are equivalent." in pout and pol_aig.is_file() and pps:
            return pol_aig, pps[-1][0], pps[-1][1], f"win{wid}_loc{loc_gain}"
        return None

    verified: list[tuple[Path, int, int, str]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(3, len(improved))) as ex:
        for res in ex.map(_stitch_and_pol, improved[:3]):
            if res is not None:
                verified.append(res)
    if not verified:
        return [], f"{mode}:stitch_cec_fail"
    best_v = min(verified, key=lambda x: (x[1], x[2]))
    return verified, f"{mode}:{len(verified)}/{len(wins)}_wins(top_loc=-{improved[0][2]}, best={best_v[1]}@{best_v[2]})"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", default="b17")
    ap.add_argument("--input", required=True, help="Start .aig or .aag")
    ap.add_argument("--gold-aig", required=True, help="Golden reference .aig for &cec")
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--budget-s", type=int, default=1200)
    ap.add_argument("--target-and", type=int, default=0)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--seed-aigs", nargs="*", default=[], help="Optional extra verified historical .aig seeds")
    args = ap.parse_args()

    scratch = Path.home() / ".gemini/antigravity/brain/7645473b-5a79-4456-89b3-d4edfd3d4719/scratch"
    abc_bin = resolve_tool(None, "SATRAR_ABC_EXE", [scratch / "berkeley-abc/abc", Path("/opt/homebrew/bin/yosys-abc")])
    satrar_bin = resolve_tool(None, "SATRAR_V2_EXE", [ROOT / "satrar-circuit-v2/build-macos/satrar_v2"])
    win_bin = resolve_tool(None, "SATRAR_AIG_WINDOW_EXE", [ROOT / "satrar-circuit-v2/build-macos/aig_window"])
    mt_bin = resolve_tool(None, "SATRAR_MOCKTURTLE_KICK", [scratch / "mockturtle_kick"])
    eg_bin = resolve_tool(None, "SATRAR_EGRAPH_KICK", [scratch / "egraph_kick"])

    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    snap_dir = out_dir / "snapshots"
    snap_dir.mkdir(exist_ok=True)

    gold_aig = Path(args.gold_aig).resolve()
    inp = Path(args.input).resolve()
    best_aig = out_dir / f"{args.name}_stage9x_best.aig"
    best_aag = out_dir / f"{args.name}_stage9x_best.aag"

    if inp.suffix == ".aag":
        shutil.copy2(inp, best_aag)
        aag_to_aig(best_aag, best_aig)
    else:
        shutil.copy2(inp, best_aig)
        aig_to_aag(best_aig, best_aag)

    M, I, L, O, A = read_aig_header(best_aig)
    prof = size_profile(A)
    choice_views = ALL_CHOICE_VIEWS[: prof["n_views"]]

    _, init_out, _ = run_abc(
        abc_bin,
        f"&cec {gold_aig} {best_aig}; &read {best_aig}; &ps; quit",
        timeout=prof["final_cec_timeout"],
    )
    if "Networks are equivalent." not in init_out:
        print("FATAL: start circuit failed golden &cec!", file=sys.stderr)
        return 1
    ips = parse_ps(init_out)
    best_and, best_lev = ips[-1]
    start_and, start_lev = best_and, best_lev

    # Immutable tight archive: sha -> dict(and, lev, path, tag, is_escape, order)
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

    def maybe_update(cand_aig: Path, cand_and: int, cand_lev: int, tag: str, is_escape: bool = False) -> int:
        nonlocal best_and, best_lev
        cap = 1.025 if is_escape else 1.012
        if cand_and <= int(best_and * cap):
            add_bank(cand_aig, cand_and, cand_lev, tag, is_escape=is_escape)
        if cand_and < best_and or (cand_and == best_and and 0 < cand_lev < best_lev):
            delta = best_and - cand_and
            best_and, best_lev = cand_and, cand_lev
            shutil.copy2(cand_aig, best_aig)
            aig_to_aag(best_aig, best_aag)
            return delta
        return 0

    add_bank(best_aig, best_and, best_lev, "init", is_escape=False)

    # Seed historical verified checkpoints (only if <= +4.5% and pass &cec against best_aig!)
    seeded = 0
    for sp_str in args.seed_aigs:
        sp = Path(sp_str).resolve()
        if not sp.is_file():
            continue
        _, sout, _ = run_abc(abc_bin, f"&cec {best_aig} {sp}; &read {sp}; &ps; quit", timeout=prof["cec_timeout"])
        sps = parse_ps(sout)
        if "Networks are equivalent." in sout and sps and sps[-1][0] <= int(best_and * 1.045):
            add_bank(sp, sps[-1][0], sps[-1][1], f"hist_{sp.stem[:12]}", is_escape=(sps[-1][0] > int(best_and * 1.015)))
            seeded += 1

    t0 = time.monotonic()
    deadline = t0 + args.budget_s
    print(
        f"=== [{args.name}] Stage 9X v2 EXTREME START: {start_and} (lev={start_lev}, L={L}, seeded={seeded}, "
        f"workers={prof['max_workers']}, max_p={prof['max_parents']}, views={len(choice_views)}) budget={args.budget_s}s ===",
        flush=True,
    )

    wave = 0
    stall_waves = 0
    history = []
    latest_hotspots: Path | None = None
    reserve_s = 60 if A >= 75000 else (40 if A >= 30000 else 25)

    while time.monotonic() < deadline - reserve_s:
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
        escape_elite = min((e for e in tight_pool if e["is_escape"]), key=lambda e: (e["and"], e["lev"]), default=None)
        hop_src = w_base_aig
        hop_tag = "best"
        if wave % 2 == 0 and shallow_elite is not None and shallow_elite["lev"] < best_lev:
            hop_src = shallow_elite["path"]
            hop_tag = f"shallow({shallow_elite['and']}@{shallow_elite['lev']})"
        elif stall_waves >= 1 and escape_elite is not None:
            hop_src = escape_elite["path"]
            hop_tag = f"escape({escape_elite['and']}@{escape_elite['lev']})"

        # ---- Phase 1: Parallel Perturb + DeepSyn/SUPER Donors ----
        s1 = (args.seed * 17 + wave * 13) % 97 + 1
        s2 = (args.seed * 29 + wave * 23) % 97 + 1
        s3 = (args.seed * 41 + wave * 31) % 97 + 1
        s4 = (args.seed * 53 + wave * 37) % 97 + 1
        ds_t = prof["ds_t"] + (6 if stall_waves >= 1 else 0)

        abc_jobs = [
            ("resub16_z",  w_base_aig, False, f"&put; balance; rewrite -z; refactor -N 15 -z; resub -K 16 -N 3; dc2; &get; {SUPER}"),
            ("ref15_z",    w_base_aig, False, f"&put; refactor -N 15 -l; rewrite -z; refactor -N 15 -z; dc2; &get; {SUPER}"),
            ("odc_g_ds",   w_base_aig, True,  f"&put; if -K 6 -g; strash; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s1}; {SUPER}"),
            ("fx6_ds",     w_base_aig, True,  f"&put; if -K 6 -a; sop; fx; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s3}; {SUPER}"),
            ("hop_ds",     hop_src,    True,  f"&deepsyn -T {ds_t + 6} -I 1 -J 120 -t -S {(s1 + s4) % 97 + 1}; {SUPER}"),
        ]
        # Add extra ODC/fx8 jobs for b17/b18 (keep b19 lean & fast per wave)
        if A < 75000:
            abc_jobs += [
                ("odc_a_ds",   w_base_aig, True, f"&put; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s2}; {SUPER}"),
                ("fx8_ds",     hop_src,    True, f"&put; if -K 8 -a; sop; fx; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 100 -t -S {s4}; {SUPER}"),
                ("odc_gia_ds", hop_src,    True, f"&if -K 6 -a; &mfs; &put; strash; dc2; &get; &deepsyn -T 18 -I 1 -J 90 -t -S {(s2 + s3) % 97 + 1}; {SUPER}"),
            ]
        else:
            # On b19, rotate odc_a_ds vs fx8_ds vs odc_gia_ds
            rot = [
                ("odc_a_ds",   w_base_aig, True, f"&put; if -K 6 -a; mfs2 -W 6 -M 1500 -L 200 -e -d; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 80 -t -S {s2}; {SUPER}"),
                ("fx8_ds",     hop_src,    True, f"&put; if -K 8 -a; sop; fx; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 80 -t -S {s4}; {SUPER}"),
                ("odc_gia_ds", hop_src,    True, f"&if -K 6 -a; &mfs; &put; strash; dc2; &get; &deepsyn -T {ds_t} -I 1 -J 80 -t -S {(s2 + s3) % 97 + 1}; {SUPER}"),
            ]
            abc_jobs.append(rot[(wave - 1) % len(rot)])

        def _run_abc_job(item):
            dname, src_p, is_esc, dcmd = item
            oaig = wdir / f"d_{dname}.aig"
            t_cap = max(35, min(prof["donor_timeout"], int(deadline - time.monotonic() - reserve_s + 15)))
            _, out, dt = run_abc(
                abc_bin,
                f"&read {src_p}; {dcmd}; &ps; &write {oaig}; &cec {w_base_aig} {oaig}; quit",
                timeout=t_cap,
            )
            ps = parse_ps(out)
            ok = ("Networks are equivalent." in out) and oaig.is_file() and bool(ps)
            return dname, oaig, ok, (ps[-1][0] if ps else 10**9), (ps[-1][1] if ps else -1), is_esc, round(dt, 1)

        def _run_ext_job(item):
            dname, kind, mode = item
            exe = mt_bin if kind == "mt" else eg_bin
            if exe is None:
                return dname, None, False, 10**9, -1, True, 0.0
            oaag = wdir / f"d_{dname}.aag"
            oaig = wdir / f"d_{dname}.aig"
            t1 = time.monotonic()
            try:
                p = subprocess.run([str(exe), "--mode", mode, "--input", str(w_base_aag), "--output", str(oaag)],
                                   capture_output=True, text=True, timeout=prof["ext_timeout"])
                if p.returncode != 0 or not oaag.is_file():
                    return dname, None, False, 10**9, -1, True, round(time.monotonic() - t1, 1)
                aag_to_aig(oaag, oaig)
                t_cap = max(35, min(prof["donor_timeout"], int(deadline - time.monotonic() - reserve_s + 15)))
                _, out, _ = run_abc(abc_bin, f"&read {oaig}; {SUPER}; &ps; &write {oaig}; &cec {w_base_aig} {oaig}; quit", timeout=t_cap)
                ps = parse_ps(out)
                ok = ("Networks are equivalent." in out) and bool(ps)
                return dname, oaig, ok, (ps[-1][0] if ps else 10**9), (ps[-1][1] if ps else -1), True, round(time.monotonic() - t1, 1)
            except Exception:
                return dname, None, False, 10**9, -1, True, round(time.monotonic() - t1, 1)

        donor_logs = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=prof["max_workers"]) as ex:
            futs = [ex.submit(_run_abc_job, it) for it in abc_jobs] + [ex.submit(_run_ext_job, it) for it in EXT_DONORS]
            for fut in concurrent.futures.as_completed(futs):
                dname, oaig, ok, dand, dlev, is_esc, dt = fut.result()
                if ok and oaig is not None:
                    maybe_update(oaig, dand, dlev, f"w{wave}_{dname}", is_escape=is_esc)
                    donor_logs.append((dand, f"{dname}={dand}@{dlev}"))
        donor_logs.sort(key=lambda x: x[0])
        print(
            f"[w{wave:02d} DONORS hop={hop_tag}] ok={len(donor_logs)} bank={len(bank)} best={best_and}@{best_lev} | "
            f"top={', '.join(s for _, s in donor_logs[:5])}",
            flush=True,
        )

        # ---- Phase 2: SAT-Guided / Shifted-Topo Window LNS (feeds stitched donors directly into Choice!) ----
        if win_bin is not None and (wave % prof["win_every"] == 0 or stall_waves >= 1) and time.monotonic() < deadline - reserve_s - 45:
            t_w = time.monotonic()
            verified_wins, wmsg = run_window_lns(
                win_bin, abc_bin, best_aag, best_aig, latest_hotspots,
                wdir, wave, args.seed, target_size=prof["win_size"], max_wins=prof["max_wins"],
                cec_timeout=prof["cec_timeout"], deadline=deadline,
            )
            wdt = round(time.monotonic() - t_w, 1)
            best_w_delta = 0
            for waig, wand, wlev, wtag in verified_wins:
                best_w_delta += maybe_update(waig, wand, wlev, f"w{wave}_{wtag}", is_escape=True)
            print(f"[w{wave:02d} WIN-LNS({wdt}s)] {wmsg} (delta=-{best_w_delta}) | best={best_and}@{best_lev}", flush=True)

        # ---- Phase 3: Tight <= +2.5% Multi-K Choice Fusion ----
        if time.monotonic() >= deadline - reserve_s:
            break
        eligible = [e for e in bank.values() if e["and"] <= int(best_and * 1.025)]
        if len(eligible) < 4:
            eligible = sorted(bank.values(), key=lambda e: e["and"])[: prof["max_parents"]]

        chosen: list[Path] = []
        seen_p: set[str] = set()
        mp = prof["max_parents"]

        def _pick(entries: list[dict], limit: int):
            added = 0
            for e in entries:
                if len(chosen) >= mp or added >= limit:
                    break
                if e["sha"] not in seen_p:
                    chosen.append(e["path"])
                    seen_p.add(e["sha"])
                    added += 1

        _pick(sorted(eligible, key=lambda e: (e["and"], e["lev"])), max(3, mp // 3))
        _pick(sorted([e for e in eligible if e["lev"] > 0], key=lambda e: (e["lev"], e["and"])), 2)
        _pick(sorted([e for e in eligible if e["lev"] > 0], key=lambda e: (-e["lev"], e["and"])), 2)
        _pick(sorted([e for e in eligible if e["is_escape"]], key=lambda e: (e["and"], e["lev"])), 2)
        _pick(sorted(eligible, key=lambda e: -e["order"]), mp)

        bsha = file_sha256(best_aig)
        if bsha not in seen_p:
            chosen.append(best_aig)

        if len(chosen) >= 2:
            store_cmds = "; ".join(f"read_aiger {p}; fraig_store" for p in chosen)

            def _run_view(item):
                vname, vcmd = item
                vaig = wdir / f"choice_{vname}.aig"
                t_cap = max(40, min(prof["choice_timeout"], int(deadline - time.monotonic() - reserve_s + 20)))
                _, vout, vdt = run_abc(
                    abc_bin,
                    f"{store_cmds}; {vcmd}; &ps; &write {vaig}; &cec {w_base_aig} {vaig}; quit",
                    timeout=t_cap,
                )
                ps = parse_ps(vout)
                ok = ("Networks are equivalent." in vout) and vaig.is_file() and bool(ps)
                return vname, vaig, ok, (ps[-1][0] if ps else 10**9), (ps[-1][1] if ps else -1), round(vdt, 1)

            vlogs = []
            with concurrent.futures.ThreadPoolExecutor(max_workers=min(prof["max_workers"], len(choice_views))) as ex:
                for vname, vaig, ok, vand, vlev, vdt in ex.map(_run_view, choice_views):
                    if ok:
                        maybe_update(vaig, vand, vlev, f"w{wave}_{vname}", is_escape=(vname.startswith("K4")))
                        vlogs.append(f"{vname}={vand}@{vlev}({vdt}s)")
                    else:
                        vlogs.append(f"{vname}=FAIL")
            print(f"[w{wave:02d} CHOICE({len(chosen)}p,<=2.5%)] {', '.join(vlogs)} | best={best_and}@{best_lev}", flush=True)

        # ---- Phase 4: Fast Gate-Native SatRAR Burst + Hotspot Dump ----
        if time.monotonic() < deadline - reserve_s:
            s_lim = min(prof["srar_lim"], max(10, int(deadline - time.monotonic() - reserve_s)))
            s_aag = wdir / "srar.aag"
            s_aig = wdir / "srar.aig"
            s_pol = wdir / "srar_pol.aig"
            hs_tsv = wdir / "hotspots.tsv"
            sres = run_satrar(
                satrar_bin, abc_bin, best_aag, s_aag,
                seed=args.seed * 1000 + wave * 73, limit_s=s_lim,
                satrar_mode="stall_lookahead", pair_probes=16, stall_rounds=6, threads=8,
                dump_hotspots=hs_tsv,
            )
            if hs_tsv.is_file() and hs_tsv.stat().st_size > 100:
                latest_hotspots = hs_tsv
            if s_aag.is_file():
                shdr = aag_to_aig(s_aag, s_aig)
                t_cap = max(35, min(prof["cec_timeout"], int(deadline - time.monotonic() - 20)))
                _, pout, _ = run_abc(
                    abc_bin,
                    f"&read {s_aig}; {SUPER}; &ps; &write {s_pol}; &cec {w_base_aig} {s_pol}; quit",
                    timeout=t_cap,
                )
                pps = parse_ps(pout)
                if "Networks are equivalent." in pout and s_pol.is_file() and pps:
                    gd = maybe_update(s_pol, pps[-1][0], pps[-1][1], f"w{wave}_srar", is_escape=False)
                    print(
                        f"[w{wave:02d} SATRAR({sres['srar_s']:.1f}s)] raw={shdr['A']} -> pol={pps[-1][0]}@{pps[-1][1]} "
                        f"(delta=-{gd}) | best={best_and}@{best_lev}",
                        flush=True,
                    )

        wave_gain = w_start_and - best_and
        stall_waves = 0 if wave_gain >= 5 else (stall_waves + 1)
        elapsed = round(time.monotonic() - t0, 1)
        history.append({
            "wave": wave, "elapsed_s": elapsed, "start_and": w_start_and,
            "end_and": best_and, "lev": best_lev, "gain": wave_gain,
            "stall_waves": stall_waves, "bank": len(bank),
        })
        print(
            f"--- [{args.name} WAVE {wave:02d} DONE] t={elapsed}s | {w_start_and} -> {best_and}@{best_lev} "
            f"(wave=-{wave_gain}, total=-{start_and - best_and}, stall={stall_waves}) ---",
            flush=True,
        )

    # Final Independent Golden &cec Verification
    _, fout, fdt = run_abc(
        abc_bin,
        f"&cec {gold_aig} {best_aig}; &read {best_aig}; &ps; quit",
        timeout=prof["final_cec_timeout"],
    )
    final_cec = "Networks are equivalent." in fout
    fps = parse_ps(fout)
    if fps:
        best_and, best_lev = fps[-1]
    aig_to_aag(best_aig, best_aag)
    fM, fI, fL, fO, fA = read_aig_header(best_aig)
    summary = {
        "name": args.name, "start_and": start_and, "start_lev": start_lev,
        "best_and": best_and, "best_lev": best_lev, "I": fI, "L": fL, "O": fO,
        "saved": start_and - best_and, "wall_s": round(time.monotonic() - t0, 2),
        "waves": wave, "final_cec_ok": final_cec, "best_aig": str(best_aig), "best_aag": str(best_aag),
        "history": history,
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(
        f"\n*** [{args.name}] STAGE 9X v2 DONE: {start_and} -> {best_and} "
        f"(lev={best_lev}, L={fL}, saved=-{start_and - best_and}, cec={final_cec}, {summary['wall_s']}s) ***",
        flush=True,
    )
    return 0 if final_cec else 1


if __name__ == "__main__":
    raise SystemExit(main())
