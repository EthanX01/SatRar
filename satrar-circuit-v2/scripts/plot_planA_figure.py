#!/usr/bin/env python3
"""Plot Figure 6: Plan A 15-Min Same-Budget Comparison (Adaptive-SatRAR vs w/o SatRAR) + Regime Diagnosis."""

from __future__ import annotations

import json
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
DATA = json.loads(
    (ROOT / "satrar-circuit-v2/results/stage9x_planA_15m_20261216/ablation_summary.json").read_text()
)
OUT = ROOT / "satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/figures/fig6_planA_15m_ablation.png"

NAVY = "#1B365D"
CORAL = "#D94F3D"
TEAL = "#2A8C82"
AMBER = "#D48806"
SLATE = "#64748B"
LIGHT = "#E2E8F0"

plt.rcParams.update({
    "font.family": "DejaVu Sans",
    "axes.edgecolor": "#CBD5E1",
    "axes.linewidth": 0.9,
    "axes.facecolor": "#FFFFFF",
    "figure.facecolor": "#FFFFFF",
    "grid.color": "#E2E8F0",
    "grid.linestyle": "--",
    "grid.linewidth": 0.7,
    "xtick.color": "#334155",
    "ytick.color": "#334155",
    "text.color": "#0F172A",
})


def clean_ax(ax):
    ax.spines["top"].set_visible(False)
    ax.spines["right"].set_visible(False)
    ax.set_axisbelow(True)


def interp_curve(timeline: list[dict], grid: np.ndarray) -> np.ndarray:
    ts = [p["elapsed_s"] for p in timeline]
    ys = [p["best_and"] for p in timeline]
    out = np.empty_like(grid, dtype=float)
    idx = 0
    for i, t in enumerate(grid):
        while idx + 1 < len(ts) and ts[idx + 1] <= t:
            idx += 1
        out[i] = ys[idx]
    return out


def main():
    fig, (ax1, ax2, ax3) = plt.subplots(1, 3, figsize=(16.2, 5.2), gridspec_kw={"width_ratios": [1.2, 0.95, 1.0]})
    fig.subplots_adjust(wspace=0.30, top=0.81, bottom=0.18, left=0.055, right=0.98)

    r_ad = next(r for r in DATA["runs"] if r["arm"] == "adaptive_satrar")
    r_wo = next(r for r in DATA["runs"] if r["arm"] == "wo_satrar")

    grid = np.linspace(0, 900, 901)
    c_ad = interp_curve(r_ad["timeline"], grid)
    c_wo = interp_curve(r_wo["timeline"], grid)

    # Panel A: 0 -> 15 min Anytime Convergence Curve
    ax1.plot(grid / 60.0, c_ad, color=CORAL, linewidth=2.2, label="Adaptive-SatRAR (15w → 18,108)", zorder=4)
    ax1.plot(grid / 60.0, c_wo, color=NAVY, linewidth=2.2, linestyle="--", label="w/o SatRAR (19w → 17,882)", zorder=4)

    ax1.axhline(19000, color=SLATE, linestyle=":", linewidth=1.0, alpha=0.75, zorder=2)
    ax1.text(14.8, 19025, "19,000 (Adapt 2.05m vs w/o 2.31m)", ha="right", fontsize=7.2, color=SLATE)
    ax1.axhline(18300, color=SLATE, linestyle=":", linewidth=1.0, alpha=0.75, zorder=2)
    ax1.text(0.3, 18322, "18,300 (w/o 7.47m vs Adapt 10.21m)", ha="left", fontsize=7.2, color=SLATE)
    ax1.axhline(18000, color=SLATE, linestyle=":", linewidth=1.0, alpha=0.75, zorder=2)
    ax1.text(0.3, 18022, "18,000 (w/o crossed at 11.90m)", ha="left", fontsize=7.2, color=SLATE)

    ax1.axvline(4.1, color=TEAL, linestyle="-.", linewidth=1.0, alpha=0.7, zorder=2)
    ax1.text(4.25, 19520, "w05: SatRAR\nre-activates\n(11x = 198s)", fontsize=7.3, color=TEAL, fontweight="bold")

    ax1.grid(True, zorder=0)
    clean_ax(ax1)
    ax1.set_xlim(0, 15.2)
    ax1.set_ylim(17800, 19780)
    ax1.set_xlabel("Wall-Clock Time (minutes, start = 19,701)", fontsize=9.5, fontweight="bold")
    ax1.set_ylabel("Golden &cec-Verified AIG ANDs", fontsize=9.5, fontweight="bold")
    ax1.set_title("A. 15-Min Anytime Trajectory (b17, seed=1)", fontsize=10.8, fontweight="bold", loc="left", pad=8)
    ax1.legend(loc="upper right", frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=7.8)

    # Panel B: Cross-Stage Evolution (Stage 8J vs Stage 9X v2 15-Min from 19,701)
    # Shows BOTH why Stage 9X K2 Choice jumped massively AND the synchronous SatRAR wave-count trade-off
    labels = ["Stage 8J\nw/o SatRAR\n(15m)", "Stage 8J\nFull\n(15m)", "Stage 9X v2\nAdapt-SatRAR\n(15m, 15w)", "Stage 9X v2\nw/o SatRAR\n(15m, 19w)"]
    vals = [19071, 18891, 18108, 17882]
    cols = [SLATE, TEAL, CORAL, NAVY]
    x2 = np.arange(len(labels))
    b2 = ax2.bar(x2, [19701 - v for v in vals], width=0.58, color=cols, zorder=3)
    ax2.grid(axis="y", zorder=0)
    clean_ax(ax2)
    ax2.set_xticks(x2)
    ax2.set_xticklabels(labels, fontsize=7.6)
    ax2.set_ylabel("Net AND Reduction in 15 Min (from 19,701)", fontsize=9.2, fontweight="bold")
    ax2.set_ylim(0, 2150)
    ax2.set_title("B. 15-Min Same-Budget: Stage 8J vs Stage 9X v2", fontsize=10.6, fontweight="bold", loc="left", pad=8)
    for bar, v in zip(b2, vals):
        d = 19701 - v
        ax2.text(bar.get_x() + bar.get_width() / 2, d + 30, f"-{d:,}\n({v:,})", ha="center", va="bottom", fontsize=7.6, fontweight="bold")

    # Panel C: Per-Wave Efficiency (+11.0%) & Formal Verification Cost (1.98%-2.06%)
    vc_ad = r_ad["verification_cost"]
    vc_wo = r_wo["verification_cost"]
    cats = ["Donor\n&cec", "Choice\n&cec", "SatRAR Pol\n&cec", "Final Gold\n&cec", "Win Glb\n&cec", "Win Loc\n&cec"]
    ad_v = [vc_ad["donor_cec_cpu_s"], vc_ad["choice_cec_cpu_s"], vc_ad["satrar_pol_cec_s"], vc_ad["final_golden_cec_s"], vc_ad["win_global_cec_cpu_s"], vc_ad["win_local_cec_cpu_s"]]
    wo_v = [vc_wo["donor_cec_cpu_s"], vc_wo["choice_cec_cpu_s"], vc_wo["satrar_pol_cec_s"], vc_wo["final_golden_cec_s"], vc_wo["win_global_cec_cpu_s"], vc_wo["win_local_cec_cpu_s"]]
    x3 = np.arange(len(cats))
    w = 0.36
    ax3.bar(x3 - w / 2, ad_v, width=w, color=CORAL, label=f"Adapt ({vc_ad['total_cec_calls']} calls, {vc_ad['cec_cpu_share_pct']}%)", zorder=3)
    ax3.bar(x3 + w / 2, wo_v, width=w, color=NAVY, label=f"w/o ({vc_wo['total_cec_calls']} calls, {vc_wo['cec_cpu_share_pct']}%)", zorder=3)
    ax3.grid(axis="y", zorder=0)
    clean_ax(ax3)
    ax3.set_xticks(x3)
    ax3.set_xticklabels(cats, fontsize=7.6)
    ax3.set_ylabel("Verification CPU Time (s)", fontsize=9.2, fontweight="bold")
    ax3.set_ylim(0, 68)
    ax3.set_title("C. 15-Min Step-by-Step &cec Cost (~2.0% CPU)", fontsize=10.6, fontweight="bold", loc="left", pad=8)
    ax3.legend(loc="upper right", frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=7.5)
    for i, (a, b) in enumerate(zip(ad_v, wo_v)):
        top = max(a, b)
        if top >= 2.0:
            ax3.text(i, top + 1.2, f"{a:.1f}/{b:.1f}s", ha="center", va="bottom", fontsize=7.0)

    fig.suptitle("Plan A (15-Min Controlled Ablation): Stage 9X K2-Choice Velocity vs Synchronous SatRAR Opportunity Cost", fontsize=12.6, fontweight="bold", y=0.95)
    fig.savefig(OUT, dpi=300)
    plt.close(fig)
    print("Saved", OUT)


if __name__ == "__main__":
    main()
