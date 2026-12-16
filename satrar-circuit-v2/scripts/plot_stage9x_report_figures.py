#!/usr/bin/env python3
"""Generate 4 publication-grade 300 DPI comparison figures for the Stage 9 & Stage 9X Report."""

from __future__ import annotations

import json
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/figures"
OUT_DIR.mkdir(parents=True, exist_ok=True)

METRICS = json.loads(
    (ROOT / "satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/report_metrics.json").read_text()
)
S9X_SUM = json.loads(
    (ROOT / "satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/summary.json").read_text()
)
PHASE1 = json.loads(
    (ROOT / "satrar-circuit-v2/results/final_report_20261215/phase1_techmap.json").read_text()
)

# Restrained Editorial palette: Navy primary, Coral accent, Teal secondary, Slate neutral
NAVY = "#1B365D"
CORAL = "#D94F3D"
TEAL = "#2A8C82"
AMBER = "#D48806"
SLATE = "#64748B"
LIGHT = "#E2E8F0"
BG = "#FFFFFF"

plt.rcParams.update({
    "font.family": "DejaVu Sans",
    "axes.edgecolor": "#CBD5E1",
    "axes.linewidth": 0.9,
    "axes.facecolor": BG,
    "figure.facecolor": BG,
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


# =============================================================================
# Figure 1: b17 Full Evolution Trajectory + Stage 9X v2 21-Wave Convergence
# =============================================================================
def plot_fig1():
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(14.5, 5.6), gridspec_kw={"width_ratios": [1.15, 1.0]})
    fig.subplots_adjust(wspace=0.28, top=0.84, bottom=0.18, left=0.07, right=0.95)

    # Panel A: Full b17 sequential progression
    stages = [
        "Original\nb17.bench",
        "ABC\nExtreme",
        "Stage 8F\nChoice",
        "Stage 8H\nMT+UCB",
        "Stage 8I\nCEX+EG",
        "Stage 9\nAdapt+Win",
        "Stage 9X\nv1 (10m)",
        "Stage 9X\nv2 (20m)",
    ]
    ands = [27567, 19701, 18690, 18645, 18589, 18546, 18476, 17569]
    levs = [93, 101, 92, 96, 98, 99, 98, 90]
    colors = [SLATE, "#475569", "#4A6FA5", "#3B6298", "#2B538A", TEAL, "#1E7870", CORAL]

    x = np.arange(len(stages))
    bars = ax1.bar(x, ands, width=0.62, color=colors, edgecolor="none", zorder=3)
    ax1.grid(axis="y", zorder=0)
    clean_ax(ax1)
    ax1.set_xticks(x)
    ax1.set_xticklabels(stages, fontsize=8.5)
    ax1.set_ylabel("2-Input AIG AND Count (Sequential, L=1,415)", fontsize=10, fontweight="bold")
    ax1.set_ylim(15000, 30500)
    ax1.set_title("A. b17 Sequential AIG Progression (All Golden &cec PASS)", fontsize=11.5, fontweight="bold", loc="left", pad=10)

    for i, (b, a, l) in enumerate(zip(bars, ands, levs)):
        pct = (a - 27567) / 27567 * 100.0
        lbl = f"{a:,}\n({pct:.1f}%)" if i > 0 else f"{a:,}\n(base)"
        weight = "bold" if i in (0, 1, 7) else "normal"
        col = CORAL if i == 7 else "#0F172A"
        ax1.text(b.get_x() + b.get_width() / 2, a + 260, lbl, ha="center", va="bottom", fontsize=7.8, fontweight=weight, color=col)

    ax1.axhline(18000, color=CORAL, linestyle=":", linewidth=1.2, alpha=0.75, zorder=2, label="18,000 milestone")

    # Twin axis for Logic Level
    ax1b = ax1.twinx()
    ax1b.spines["top"].set_visible(False)
    ax1b.spines["left"].set_visible(False)
    ax1b.spines["right"].set_color("#94A3B8")
    ax1b.plot(x, levs, color=NAVY, marker="o", markersize=5.5, linewidth=1.6, linestyle="--", label="Logic Level", zorder=4)
    ax1b.set_ylabel("AIG Logic Level (Depth)", fontsize=9.5, color=NAVY)
    ax1b.set_ylim(75, 125)
    ax1b.tick_params(axis="y", colors=NAVY)
    for i in (0, 1, 5, 7):
        off = -4.2 if i == 0 else 2.6
        ax1b.text(i, levs[i] + off, f"L={levs[i]}", ha="center", fontsize=8, fontweight="bold", color=NAVY)

    # Panel B: Wave-by-wave Stage 9X v2 convergence
    waves = METRICS["stage9x_v2_waves"]
    ts = [0.0] + [w["elapsed_s"] / 60.0 for w in waves]
    ys = [18476] + [w["end_and"] for w in waves]
    ls = [98] + [w["lev"] for w in waves]

    ax2.plot(ts, ys, color=CORAL, linewidth=2.4, marker="o", markersize=4.5, label="AIG AND Count", zorder=4)
    ax2.fill_between(ts, ys, 17400, color=CORAL, alpha=0.07, zorder=2)
    ax2.axhline(18000, color=SLATE, linestyle="--", linewidth=1.1, zorder=2)
    ax2.text(13.2, 18020, "18,000 milestone (crossed at 4.3m)", fontsize=8, color=SLATE)
    ax2.grid(True, zorder=0)
    clean_ax(ax2)
    ax2.set_xlabel("Wall-Clock Time (minutes, 21 Waves)", fontsize=10, fontweight="bold")
    ax2.set_ylabel("2-Input AIG AND Count", fontsize=10, fontweight="bold", color=CORAL)
    ax2.set_ylim(17450, 18600)
    ax2.set_xlim(-0.4, 20.6)
    ax2.set_title("B. Stage 9X v2 20-Min Trajectory (18,476 → 17,569)", fontsize=11.5, fontweight="bold", loc="left", pad=10)

    # Key milestone callouts
    ax2.annotate("w04: -194 ANDs\n(K2 -104, SatRAR -40)", xy=(ts[4], ys[4]), xytext=(6.2, 18310),
                 arrowprops=dict(arrowstyle="->", color="#334155", lw=1.0), fontsize=8, fontweight="bold")
    ax2.annotate("w05: 17,873\n(first <18k!)", xy=(ts[5], ys[5]), xytext=(7.8, 18110),
                 arrowprops=dict(arrowstyle="->", color=CORAL, lw=1.0), fontsize=8, fontweight="bold", color=CORAL)
    ax2.annotate("Final: 17,569 @ L=90\n(-907 ANDs, -8 Levels)", xy=(ts[-1], ys[-1]), xytext=(11.8, 17755),
                 arrowprops=dict(arrowstyle="->", color=CORAL, lw=1.2), fontsize=8.5, fontweight="bold", color=CORAL)

    ax2b = ax2.twinx()
    ax2b.spines["top"].set_visible(False)
    ax2b.spines["left"].set_visible(False)
    ax2b.spines["right"].set_color("#94A3B8")
    ax2b.plot(ts, ls, color=NAVY, linewidth=1.4, linestyle=":", marker="s", markersize=3.2, alpha=0.85, label="Logic Level")
    ax2b.set_ylabel("Logic Level", fontsize=9.5, color=NAVY)
    ax2b.set_ylim(78, 108)
    ax2b.tick_params(axis="y", colors=NAVY)

    fig.suptitle("ITC99 b17 Sequential Compression Breakthrough: 27,567 → 17,569 (-36.27%, L=93 → 90)", fontsize=13.5, fontweight="bold", y=0.96)
    fig.savefig(OUT_DIR / "fig1_b17_evolution_trajectory.png", dpi=300)
    plt.close(fig)


# =============================================================================
# Figure 2: Stage 9X v2 Operator Attribution + Orthogonal Synergy on Tai b17_C
# =============================================================================
def plot_fig2():
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(14.5, 5.4), gridspec_kw={"width_ratios": [1.15, 1.0]})
    fig.subplots_adjust(wspace=0.28, top=0.83, bottom=0.18, left=0.07, right=0.96)

    # Panel A: Per-wave stacked operator gain in Stage 9X v2 (21 waves)
    waves = METRICS["stage9x_v2_waves"]
    w_idx = np.arange(1, len(waves) + 1)
    g_abc = np.array([w["donor_gain"] if not (w["donor_top"].startswith("mt_") or w["donor_top"].startswith("egraph")) else 0 for w in waves])
    g_mteg = np.array([w["donor_gain"] if (w["donor_top"].startswith("mt_") or w["donor_top"].startswith("egraph")) else 0 for w in waves])
    g_ch = np.array([w["choice_gain"] for w in waves])
    g_sr = np.array([w["satrar_gain"] for w in waves])

    ax1.bar(w_idx, g_ch, color=NAVY, label=f"Tight Multi-K Choice (K2/K3/K4): -{g_ch.sum()} (49.8%)", zorder=3)
    ax1.bar(w_idx, g_abc, bottom=g_ch, color=TEAL, label=f"ODC / DeepSyn / ABC Donors: -{g_abc.sum()} (23.4%)", zorder=3)
    ax1.bar(w_idx, g_sr, bottom=g_ch + g_abc, color=CORAL, label=f"Gate-Native SatRAR v2 (10s/w): -{g_sr.sum()} (19.8%)", zorder=3)
    ax1.bar(w_idx, g_mteg, bottom=g_ch + g_abc + g_sr, color=AMBER, label=f"EPFL Mockturtle + E-Graph: -{g_mteg.sum()} (6.9%)", zorder=3)

    ax1.grid(axis="y", zorder=0)
    clean_ax(ax1)
    ax1.set_xticks(w_idx)
    ax1.set_xticklabels([f"w{i}" for i in w_idx], fontsize=8)
    ax1.set_xlabel("Stage 9X v2 Wave Number (20-min run on sequential b17)", fontsize=9.8, fontweight="bold")
    ax1.set_ylabel("AND Gates Reduced per Wave", fontsize=10, fontweight="bold")
    ax1.set_ylim(0, 225)
    ax1.set_title("A. Stage 9X v2 Per-Wave Operator Attribution (Total = -907 ANDs)", fontsize=11.2, fontweight="bold", loc="left", pad=10)
    ax1.legend(frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=8.4, loc="upper right")

    totals = g_ch + g_abc + g_sr + g_mteg
    for i, t in zip(w_idx, totals):
        if t >= 15:
            ax1.text(i, t + 3, f"-{t}", ha="center", va="bottom", fontsize=7.5, fontweight="bold")

    # Panel B: Waterfall on Tai's b17_srar_16534.aig (b17_C comb, L=0, 163.4s)
    steps = [
        "Tai R14\nBaseline",
        "W1:\nE-Graph",
        "W1: DeepSyn\n+ RRR2",
        "W1: Ours\nSatRAR v2",
        "W2: Donors\n+ RRR2",
        "W2: Ours\nSatRAR v2",
        "Final\n(163.4s)",
    ]
    vals = [16534, 16528, 16520, 16508, 16498, 16496, 16496]
    deltas = [0, -6, -8, -12, -10, -2, -38]
    x2 = np.arange(len(steps))
    bar_cols = [SLATE, AMBER, TEAL, CORAL, TEAL, CORAL, NAVY]

    # Plot step-down bars from 16475 baseline for clear visual contrast
    base_y = 16475
    heights = [v - base_y for v in vals]
    b2 = ax2.bar(x2, heights, bottom=base_y, width=0.58, color=bar_cols, zorder=3)
    ax2.grid(axis="y", zorder=0)
    clean_ax(ax2)
    ax2.set_xticks(x2)
    ax2.set_xticklabels(steps, fontsize=8.2)
    ax2.set_ylabel("2-Input AIG AND Count (Comb b17_C, L=0)", fontsize=10, fontweight="bold")
    ax2.set_ylim(16475, 16548)
    ax2.axhline(16500, color=CORAL, linestyle=":", linewidth=1.2, alpha=0.8, label="16,500 threshold")
    ax2.legend(loc="upper right", frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=8.0)
    ax2.set_title("B. Synergy on Tai's b17_srar_16534 (b17_C, &cec PASS)", fontsize=11.0, fontweight="bold", loc="left", pad=10)

    for i, (bar, v, d) in enumerate(zip(b2, vals, deltas)):
        txt = f"{v:,}" if i == 0 else (f"{v:,}\n(total {d})" if i == len(vals) - 1 else f"{v:,}\n({d})")
        c = CORAL if i in (3, 5, 6) else "#0F172A"
        ax2.text(bar.get_x() + bar.get_width() / 2, v + 1.2, txt, ha="center", va="bottom", fontsize=7.9, fontweight="bold", color=c)

    fig.suptitle("Operator Contribution & Cross-Baseline Synergy Verification", fontsize=13.5, fontweight="bold", y=0.96)
    fig.savefig(OUT_DIR / "fig2_operator_breakdown_and_tai_synergy.png", dpi=300)
    plt.close(fig)


# =============================================================================
# Figure 3: Post-Technology-Mapping Hardware Dominance on b17 (4-Panel)
# =============================================================================
def plot_fig3():
    p1 = PHASE1["b17"]
    s9 = METRICS["techmap"]["b17_stage9"]
    s9x = METRICS["techmap"]["b17_stage9x_v2"]

    labels = ["Original", "ABC\nExtreme", "Stage 8I", "Stage 9", "Stage 9X v2\n(17,569)"]
    cols = [SLATE, "#475569", NAVY, TEAL, CORAL]
    x = np.arange(len(labels))

    fig, axes = plt.subplots(1, 4, figsize=(15.5, 4.7))
    fig.subplots_adjust(wspace=0.30, top=0.80, bottom=0.18, left=0.055, right=0.985)

    panels = [
        ("A. 2-Input AIG ANDs",
         [p1["original"]["aig_and"], p1["abc_extreme"]["aig_and"], p1["stage8i_best"]["aig_and"], s9["aig_and"], s9x["aig_and"]],
         [f"L={p1['original']['aig_lev']}", f"L={p1['abc_extreme']['aig_lev']}", f"L={p1['stage8i_best']['aig_lev']}", f"L={s9['aig_lev']}", f"L={s9x['aig_lev']}"],
         "AND Gates", 31500),
        ("B. FPGA 4-LUTs (if -K 4 -a)",
         [p1["original"]["lut4"], p1["abc_extreme"]["lut4"], p1["stage8i_best"]["lut4"], s9["lut4"], s9x["lut4"]],
         [f"L={p1['original']['lut4_lev']}", f"L={p1['abc_extreme']['lut4_lev']}", f"L={p1['stage8i_best']['lut4_lev']}", f"L={s9['lut4_lev']}", f"L={s9x['lut4_lev']}"],
         "4-LUT Count", 12000),
        ("C. FPGA 6-LUTs (if -K 6 -a)",
         [p1["original"]["lut6"], p1["abc_extreme"]["lut6"], p1["stage8i_best"]["lut6"], s9["lut6"], s9x["lut6"]],
         [f"L={p1['original']['lut6_lev']}", f"L={p1['abc_extreme']['lut6_lev']}", f"L={p1['stage8i_best']['lut6_lev']}", f"L={s9['lut6_lev']}", f"L={s9x['lut6_lev']}"],
         "6-LUT Count", 7900),
        ("D. MCNC ASIC Area (map -a)",
         [p1["original"]["asic_area"], p1["abc_extreme"]["asic_area"], p1["stage8i_best"]["asic_area"], s9["asic_area"], s9x["asic_area"]],
         [f"{p1['original']['asic_delay']:.1f}ns", f"{p1['abc_extreme']['asic_delay']:.1f}ns", f"{p1['stage8i_best']['asic_delay']:.1f}ns", f"{s9['asic_delay']:.1f}ns", f"{s9x['asic_delay']:.1f}ns"],
         "Standard-Cell Area", 54500),
    ]

    for ax, (title, vals, sub, ylabel, ymax) in zip(axes, panels):
        bars = ax.bar(x, vals, width=0.60, color=cols, zorder=3)
        ax.grid(axis="y", zorder=0)
        clean_ax(ax)
        ax.set_xticks(x)
        ax.set_xticklabels(labels, fontsize=8.0)
        ax.set_ylabel(ylabel, fontsize=9.2, fontweight="bold")
        ax.set_ylim(0, ymax)
        ax.set_title(title, fontsize=10.5, fontweight="bold", loc="left", pad=8)
        for i, (b, v, s) in enumerate(zip(bars, vals, sub)):
            vs = f"{int(round(v)):,}"
            pct = (v - vals[1]) / vals[1] * 100.0
            tag = f"{vs}\n({s})" if i < 4 else f"{vs}\n({s})\n[{pct:+.1f}%]"
            ax.text(b.get_x() + b.get_width() / 2, v + ymax * 0.015, tag,
                    ha="center", va="bottom", fontsize=7.5,
                    fontweight="bold" if i == 4 else "normal",
                    color=CORAL if i == 4 else "#0F172A")

    fig.suptitle("Post-Technology-Mapping Hardware Dominance on Sequential b17 ([%] = Stage 9X v2 vs ABC Extreme)", fontsize=12.8, fontweight="bold", y=0.95)
    fig.savefig(OUT_DIR / "fig3_post_mapping_hardware_dominance.png", dpi=300)
    plt.close(fig)


# =============================================================================
# Figure 4: Stage 9 Controlled A/B, b18 Scaling Rebalance & Full ITC99 Summary
# =============================================================================
def plot_fig4():
    fig, (ax1, ax2, ax3) = plt.subplots(1, 3, figsize=(15.5, 5.0), gridspec_kw={"width_ratios": [1.05, 0.95, 1.15]})
    fig.subplots_adjust(wspace=0.30, top=0.81, bottom=0.19, left=0.055, right=0.98)

    # Panel A: Stage 9 Controlled 5-min A/B on b17 (start 19,701 @ L=101)
    ab_labels = ["Stage 8J\n(5m mean)", "Stage 9\nFull (L=87)", "Stage 9\nTopo-Win", "Stage 9\nSAT-Win"]
    ab_gains = [421.7, 511, 546, 569]
    ab_finals = ["19,279.3", "19,190", "19,155", "19,132"]
    ab_cols = [SLATE, NAVY, TEAL, CORAL]
    x1 = np.arange(len(ab_labels))
    b1 = ax1.bar(x1, ab_gains, width=0.58, color=ab_cols, zorder=3)
    ax1.grid(axis="y", zorder=0)
    clean_ax(ax1)
    ax1.set_xticks(x1)
    ax1.set_xticklabels(ab_labels, fontsize=8.4)
    ax1.set_ylabel("Net AND Reduction in 5 Min (from 19,701)", fontsize=9.2, fontweight="bold")
    ax1.set_ylim(0, 675)
    ax1.set_title("A. Stage 9 5-Min A/B on b17 (+34.9%)", fontsize=10.8, fontweight="bold", loc="left", pad=8)
    for i, (b, g, f) in enumerate(zip(b1, ab_gains, ab_finals)):
        extra = f"\n(+{(g/421.7-1)*100:.1f}%)" if i > 0 else "\n(baseline)"
        ax1.text(b.get_x() + b.get_width() / 2, g + 10, f"-{g:.0f}\n({f}){extra}",
                 ha="center", va="bottom", fontsize=7.6,
                 fontweight="bold" if i == 3 else "normal",
                 color=CORAL if i == 3 else "#0F172A")

    # Panel B: b18 Adaptive SatRAR Budget Rebalancing (Stage 8J vs Stage 9)
    cats = ["Stage 8J\n(Static 4x/gen)", "Stage 9\n(Adaptive EMA)"]
    srar_pct = [51.1, 25.2]
    other_pct = [48.9, 74.8]
    x2 = np.arange(len(cats))
    ax2.bar(x2, srar_pct, width=0.48, color=CORAL, label="SatRAR Time Share (%)", zorder=3)
    ax2.bar(x2, other_pct, bottom=srar_pct, width=0.48, color=NAVY, label="RRR + Choice + Window LNS (%)", zorder=3)
    ax2.grid(axis="y", zorder=0)
    clean_ax(ax2)
    ax2.set_xticks(x2)
    ax2.set_xticklabels(cats, fontsize=8.8)
    ax2.set_ylabel("Wall-Time Budget Share (%)", fontsize=9.2, fontweight="bold")
    ax2.set_ylim(0, 118)
    ax2.set_title("B. b18 Budget Rebalance (8m: -2,903 ANDs)", fontsize=10.8, fontweight="bold", loc="left", pad=8)
    ax2.legend(loc="upper center", frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=7.6)
    for i, sp in enumerate(srar_pct):
        ax2.text(i, sp / 2, f"SatRAR\n{sp:.1f}%", ha="center", va="center", color="white", fontweight="bold", fontsize=8.8)
        ax2.text(i, sp + (100 - sp) / 2, f"Other\n{100-sp:.1f}%", ha="center", va="center", color="white", fontweight="bold", fontsize=8.4)

    # Panel C: Full ITC99 Certified Summary (b17, b18, b19) — % Reduction vs Original
    ckts = ["b17\n(Stage 9X v2)", "b18\n(Stage 9X v2)", "b19\n(Stage 9X v2)"]
    abc_red = [(27567 - 19701) / 27567 * 100, (81710 - 55479) / 81710 * 100, (163520 - 112254) / 163520 * 100]
    s8i_red = [(27567 - 18589) / 27567 * 100, (81710 - 51121) / 81710 * 100, (163520 - 102272) / 163520 * 100]
    cur_red = [(27567 - 17569) / 27567 * 100, (81710 - 49972) / 81710 * 100, (163520 - 99918) / 163520 * 100]
    cur_ands = ["17,569\n(-2,132 vs ABC)", "49,972\n(-5,507 vs ABC)", "99,918\n(-12,336 vs ABC)"]

    x3 = np.arange(len(ckts))
    w = 0.25
    ax3.bar(x3 - w, abc_red, width=w, color=SLATE, label="ABC Extreme (5m)", zorder=3)
    ax3.bar(x3, s8i_red, width=w, color=NAVY, label="Stage 8I Best", zorder=3)
    b3 = ax3.bar(x3 + w, cur_red, width=w, color=CORAL, label="Stage 9 / 9X Best", zorder=3)
    ax3.grid(axis="y", zorder=0)
    clean_ax(ax3)
    ax3.set_xticks(x3)
    ax3.set_xticklabels(ckts, fontsize=8.8)
    ax3.set_ylabel("AIG AND Reduction vs Original (%)", fontsize=9.2, fontweight="bold")
    ax3.set_ylim(0, 52)
    ax3.set_title("C. Certified ITC99 Summary (All Golden &cec PASS)", fontsize=10.8, fontweight="bold", loc="left", pad=8)
    ax3.legend(loc="upper center", ncol=3, frameon=True, facecolor="white", edgecolor=LIGHT, fontsize=7.0, columnspacing=0.8, handlelength=1.4)
    for bar, r, lbl in zip(b3, cur_red, cur_ands):
        ax3.text(bar.get_x() + bar.get_width() / 2, r + 0.8, f"{r:.2f}%\n{lbl}",
                 ha="center", va="bottom", fontsize=7.0, fontweight="bold", color=CORAL)

    fig.suptitle("Stage 9 Controlled Ablation, Adaptive Scaling & Full Certified ITC99 Benchmark Summary", fontsize=13.2, fontweight="bold", y=0.95)
    fig.savefig(OUT_DIR / "fig4_stage9_ablation_and_scaling.png", dpi=300)
    plt.close(fig)


if __name__ == "__main__":
    plot_fig1()
    plot_fig2()
    plot_fig3()
    plot_fig4()
    print("Generated 4 figures in", OUT_DIR)
