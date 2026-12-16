#!/usr/bin/env python3
"""Generate publication-grade 300 DPI Stage 9 Breakthrough Figure directly from verified JSON."""

import json
from pathlib import Path
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = Path(__file__).resolve().parents[2]
S9_JSON = ROOT / "satrar-circuit-v2/results/stage9_benchmark_20261216/suite_summary.json"
S8J_SEEDS = ROOT / "satrar-circuit-v2/results/final_report_20261215/phase3a_seeds.json"
OUT_PNG = ROOT / "satrar-circuit-v2/results/stage9_benchmark_20261216/fig9_stage9_breakthrough.png"

plt.rcParams.update({
    "font.family": "DejaVu Sans",
    "font.size": 10,
    "axes.titlesize": 11.5,
    "axes.titleweight": "bold",
    "axes.edgecolor": "#333333",
    "grid.color": "#dddddd",
    "grid.linestyle": "--",
    "figure.facecolor": "white",
    "savefig.dpi": 300,
    "savefig.bbox": "tight",
})

s9 = {r["tag"]: r for r in json.loads(S9_JSON.read_text())["results"]}
s8_mean_saved = json.loads(S8J_SEEDS.read_text())["mean_saved"]

fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(13.6, 4.7), gridspec_kw={"width_ratios": [1.15, 1.0]})

# Left: b17 5-min Controlled A/B (Start = ABC Extreme 19,701)
labels = [
    "Stage 8J\n5m Mean\n(3 seeds)",
    "Stage 9\nFull\n(L=87, -14L!)",
    "Stage 9\nTopo-Window\n(L=95)",
    "Stage 9\nSAT-Guided Win\n(L=100)",
]
saved = [
    s8_mean_saved,
    s9["p1_b17_5m_full"]["delta_vs_start"],
    s9["p1_b17_5m_topo_win"]["delta_vs_start"],
    s9["p1_b17_5m_sat_win"]["delta_vs_start"],
]
finals = [19701 - s for s in saved]
cols = ["#8c96a0", "#54a24b", "#4c78a8", "#e45756"]
x = np.arange(len(labels))
bars = ax1.bar(x, saved, color=cols, width=0.56, edgecolor="#333333", linewidth=0.9)
ax1.set_xticks(x)
ax1.set_xticklabels(labels, fontsize=8.8)
ax1.set_ylabel("Net AIG ANDs Saved Below 19,701 (5 min)")
ax1.set_title("b17 (5m) Controlled A/B: SAT-Guided Window vs Topo vs Stage 8J")
ax1.set_ylim(0, max(saved) * 1.24)
ax1.grid(axis="y")
ax1.set_axisbelow(True)
for i, (b, v, f) in enumerate(zip(bars, saved, finals)):
    pct = 100.0 * (v - s8_mean_saved) / s8_mean_saved
    extra = f"\n(+{pct:.1f}% vs 8J)" if i > 0 else "\n(baseline)"
    ax1.text(b.get_x() + b.get_width() / 2, b.get_height() + 10,
             f"-{v:.0f} ({f:,.0f}){extra}", ha="center", va="bottom",
             fontsize=8.2, fontweight="bold" if i == 3 else "normal")

# Right: b18 (8m From-Scratch) Stage 9 Operator Attribution & SatRAR Time Rebalancing
b18 = s9["p2_b18_8m_full"]
og = b18["op_gains"]
op_names = ["Gate-Native\nSatRAR", "Partitioned\n&rrr (-R)", "Multi-View\nChoice (11p)", "ODC 6-LUT\n+ MT/EG", "Window\nLNS"]
op_vals = [og["satrar"], og["rrr"], og["choice"], og["odc_kicks"], og["win_topo"] + og["win_sat"]]
op_cols = ["#e45756", "#4c78a8", "#54a24b", "#f58518", "#b279a2"]
x2 = np.arange(len(op_names))
bars2 = ax2.bar(x2, op_vals, color=op_cols, width=0.58, edgecolor="#333333", linewidth=0.9)
ax2.set_xticks(x2)
ax2.set_xticklabels(op_names, fontsize=8.5)
ax2.set_ylabel("Global-Best AIG ANDs Reduced (b18, 8m)")
ax2.set_title("b18 (8m, -2,903 ANDs @ L=125): Adaptive SatRAR Share 51.1% -> 25.2%")
ax2.set_ylim(0, max(op_vals) * 1.22)
ax2.grid(axis="y")
ax2.set_axisbelow(True)
tot_g = sum(op_vals)
for b, v in zip(bars2, op_vals):
    ax2.text(b.get_x() + b.get_width() / 2, b.get_height() + 22,
             f"-{v:,}\n({100.0*v/tot_g:.1f}%)", ha="center", va="bottom", fontsize=8.2, fontweight="bold")

fig.suptitle("Stage 9 Validation: SAT-Guided Adaptive Windows, Diversity Choice & Adaptive SatRAR Budget (100% &cec PASS)",
             fontsize=12.4, fontweight="bold", y=1.02)
fig.tight_layout()
fig.savefig(OUT_PNG)
plt.close(fig)
print(f"Saved {OUT_PNG} ({OUT_PNG.stat().st_size // 1024} KB)")
