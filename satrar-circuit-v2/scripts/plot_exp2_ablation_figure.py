#!/usr/bin/env python3
"""Plot Figure 5: Experiment 2 Controlled Ablation (Full vs w/o SatRAR, 3 seeds x 300s) & Verification Cost."""

from __future__ import annotations

import json
import statistics
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
DATA = json.loads(
    (ROOT / "satrar-circuit-v2/results/stage9x_exp2_ablation_20261216/ablation_summary.json").read_text()
)
OUT = ROOT / "satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/figures/fig5_exp2_satrar_ablation_and_vcost.png"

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
    fig, (ax1, ax2, ax3) = plt.subplots(1, 3, figsize=(16.0, 5.2), gridspec_kw={"width_ratios": [1.15, 0.95, 1.05]})
    fig.subplots_adjust(wspace=0.30, top=0.81, bottom=0.18, left=0.055, right=0.98)

    grid = np.linspace(0, 300, 301)
    by_arm = {k: [r for r in DATA["runs"] if r["arm"] == k] for k in ("full", "wo_satrar")}

    # Panel A: Anytime Convergence Curve (mean ± std band across 3 seeds) + TTT milestones
    for arm, label, col, ls in [
        ("full", "Full Stage 9X (w/ SatRAR, 5.0 waves)", CORAL, "-"),
        ("wo_satrar", "w/o SatRAR (6.33 waves)", NAVY, "--"),
    ]:
        curves = np.array([interp_curve(r["timeline"], grid) for r in by_arm[arm]])
        mean_c = curves.mean(axis=0)
        std_c = curves.std(axis=0, ddof=1)
        ax1.plot(grid, mean_c, color=col, linewidth=2.2, linestyle=ls, label=label, zorder=4)
        ax1.fill_between(grid, mean_c - std_c, mean_c + std_c, color=col, alpha=0.14, zorder=2)

    ax1.axhline(19000, color=SLATE, linestyle=":", linewidth=1.1, zorder=2)
    ax1.axhline(18600, color=TEAL, linestyle=":", linewidth=1.1, zorder=2)
    ax1.text(296, 19018, "TTT 19,000 (Full 116.8s vs w/o 111.9s)", fontsize=7.6, color=SLATE, ha="right")
    ax1.text(8, 18565, "TTT 18,600 (s1: Full 238.2s vs w/o 246.5s)", fontsize=7.6, color=TEAL)
    ax1.grid(True, zorder=0)
    clean_ax(ax1)
    ax1.set_xlim(0, 305)
    ax1.set_ylim(18450, 19780)
    ax1.set_xlabel("Wall-Clock Time (seconds, start = 19,701)", fontsize=9.5, fontweight="bold")
    ax1.set_ylabel("Golden &cec-Verified AIG ANDs", fontsize=9.5, fontweight="bold")
    ax1.set_title("A. Anytime Trajectory (3-Seed Mean ± Std)", fontsize=10.8, fontweight="bold", loc="left", pad=8)
    ax1.legend(loc="upper right", frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=7.8)

    # Panel B: Two-Axis Comparison — Wave-1 & Per-Wave Efficiency vs 300s Final Mean
    metrics = ["Wave 1 Gain\n(3/3 Full wins)", "Avg Gain / Wave\n(+21.3% Full)", "300s Total Gain\n(5.0 vs 6.33 waves)"]
    full_w1 = statistics.mean(19701 - interp_curve(r["timeline"], np.array([62.0]))[0] for r in by_arm["full"])
    # Exact Wave 1 gains from timeline/log: full=[532,596,582], wo=[487,519,517]
    full_vals = [570.0, 1059.67 / 5.0, 1059.67]
    wo_vals = [507.67, 1106.33 / 6.3333, 1106.33]
    x2 = np.arange(len(metrics))
    w = 0.34
    b_f = ax2.bar(x2 - w / 2, full_vals, width=w, color=CORAL, label="Full (w/ SatRAR)", zorder=3)
    b_w = ax2.bar(x2 + w / 2, wo_vals, width=w, color=NAVY, label="w/o SatRAR", zorder=3)
    ax2.grid(axis="y", zorder=0)
    clean_ax(ax2)
    ax2.set_xticks(x2)
    ax2.set_xticklabels(metrics, fontsize=8.2)
    ax2.set_ylabel("AND Gates Reduced", fontsize=9.5, fontweight="bold")
    ax2.set_ylim(0, 1300)
    ax2.set_title("B. Per-Wave Efficiency vs 300s Opportunity Cost", fontsize=10.8, fontweight="bold", loc="left", pad=8)
    ax2.legend(loc="upper left", frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=7.8)
    for bar, v in zip(b_f, full_vals):
        ax2.text(bar.get_x() + bar.get_width() / 2, v + 18, f"-{v:.0f}", ha="center", va="bottom", fontsize=7.8, fontweight="bold", color=CORAL)
    for bar, v in zip(b_w, wo_vals):
        ax2.text(bar.get_x() + bar.get_width() / 2, v + 18, f"-{v:.0f}", ha="center", va="bottom", fontsize=7.8, fontweight="bold", color=NAVY)

    # Panel C: Exact Step-by-Step Verification Cost Breakdown (CPU seconds across 69 &cec calls)
    cats = ["Donor\n(44 calls)", "Choice\n(16 calls)", "Final Gold\n(1 call)", "SatRAR Pol\n(4 calls)", "Win Global\n(1 call)", "Win Local\n(3 calls)"]
    full_vc = by_arm["full"]
    cec_means = [
        statistics.mean(r["verification_cost"]["donor_cec_cpu_s"] for r in full_vc),
        statistics.mean(r["verification_cost"]["choice_cec_cpu_s"] for r in full_vc),
        statistics.mean(r["verification_cost"]["final_golden_cec_s"] for r in full_vc),
        statistics.mean(r["verification_cost"]["satrar_pol_cec_s"] for r in full_vc),
        statistics.mean(r["verification_cost"]["win_global_cec_cpu_s"] for r in full_vc),
        statistics.mean(r["verification_cost"]["win_local_cec_cpu_s"] for r in full_vc),
    ]
    x3 = np.arange(len(cats))
    cols3 = [NAVY, TEAL, CORAL, AMBER, "#4A6FA5", SLATE]
    b3 = ax3.bar(x3, cec_means, width=0.58, color=cols3, zorder=3)
    ax3.grid(axis="y", zorder=0)
    clean_ax(ax3)
    ax3.set_xticks(x3)
    ax3.set_xticklabels(cats, fontsize=7.8)
    ax3.set_ylabel("Mean &cec Verification CPU Time (s)", fontsize=9.5, fontweight="bold")
    ax3.set_ylim(0, 17.5)
    ax3.set_title("C. Step-by-Step &cec Cost (24.6s / 2.31% CPU)", fontsize=10.5, fontweight="bold", loc="left", pad=8)
    for bar, v in zip(b3, cec_means):
        ax3.text(bar.get_x() + bar.get_width() / 2, v + 0.35, f"{v:.2f}s", ha="center", va="bottom", fontsize=7.8, fontweight="bold")

    ax3.text(
        0.98, 0.92,
        "Full: 69 calls, 24.63s / 1,066s CPU (2.31%)\nw/o SatRAR: 84 calls, 28.28s / 1,262s (2.24%)\n6/6 Independent Golden &cec = PASS",
        transform=ax3.transAxes, ha="right", va="top", fontsize=7.5,
        bbox=dict(boxstyle="round,pad=0.35", facecolor="#F8FAFC", edgecolor=LIGHT),
    )

    fig.suptitle("Experiment 2: Controlled Same-Budget Ablation (Full vs w/o SatRAR on b17) & Formal Verification Overhead", fontsize=12.8, fontweight="bold", y=0.95)
    fig.savefig(OUT, dpi=300)
    plt.close(fig)
    print("Saved", OUT)


if __name__ == "__main__":
    main()
