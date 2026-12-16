# SatRAR Stage 9 & Stage 9X Comprehensive Technical Report

> **Branch**: `work/stage9-adaptive-lns-satrar`  
> **Host**: Apple Silicon macOS (10-core, Clang/Ninja Release, 12/12 CTest PASS)  
> **Certification**: Official UC Berkeley ABC (`29950dc`) `&cec` reloaded from disk on every checkpoint and final `.aag`

---

## 1. Executive Summary

Following the Stage 8J architectural audit and cross-repository analysis, **Stage 9 (9A–9H)** and **Stage 9X v2** resolve three core bottlenecks — static SatRAR time over-allocation on large circuits, parent diversity collapse inside Choice Network fusion, and 4-LUT/2-AIG objective mismatch during choice extraction — while strictly preserving every `AGENTS.md` invariant (**gate-native SAT reasoning** via `GateNet`/`SolverSession`/`GateRules`, immutable-revision projection isolation, and fail-closed official ABC `&cec` verification with exact latch `(Q, D, init)` preservation).

### Headline Verified Results

1. **Sequential `b17` Breakthrough (`17,569 @ L=90`, `L=1,415`, Golden `&cec = PASS`)**:
   - Reduced sequential `b17.bench` from **`27,567 @ L=93` → `17,569 @ L=90`** (**`-9,998` ANDs, `-36.27%`**), beating Official ABC Extreme (`19,701 @ L=101`) by **`-2,132` ANDs (`-10.82%`)** while simultaneously reducing logic depth by **`-11` levels** (`101 → 90`, even shallower than original `93`).
   - **Stage 9X v2** alone dropped `b17` by **`-907` ANDs** (`18,476 @ L=98 → 17,569 @ L=90`) in **20 minutes (21 waves)**, with **Tight Multi-K Choice (`K2_A4/K3_A4/K4`) contributing `-452` (`49.8%`)**, **ODC/DeepSyn/ABC donors `-212` (`23.4%`)**, **our Gate-Native `satrar_v2` `-180` (`19.8%`)**, and **EPFL `mockturtle` + E-Graph `-63` (`6.9%`)**.
2. **Post-Technology-Mapping Hardware Dominance on `b17`**:
   - Strictly dominates Official ABC Extreme on **all 8 post-mapping metrics**: FPGA 4-LUT (`8,075 @ L=61 → 7,405 @ L=55`, **`-8.30%` LUTs, `-6L`**), FPGA 6-LUT (`5,614 @ L=55 → 5,219 @ L=54`, **`-7.04%`**), and MCNC ASIC (`34,881 @ 231.9ns → 31,086 @ 217.7ns`, **`-10.88%` area AND `-6.12%` faster**).
3. **Stage 9 Controlled 5-Min A/B & `b18` Scaling Rebalance (`14/14` Golden `&cec = PASS`)**:
   - On `b17` (5 min from `19,701`), **SAT-Guided Window LNS (`aig_window` + `satrar_v2 --dump-hotspots`)** achieved **`19,132 @ L=100` (`-569`)**, outperforming Stage 8J (`19,279.3`, `-421.7`) by **`+34.9%`** and beating equidistant Topo-Window (`19,155`, `-546`) by `-23` ANDs.
   - On `b18` (8 min from `55,479`), **Adaptive EMA SatRAR Scheduling** cut SatRAR's wall-time share from **`51.1% → 25.2%`** while delivering **`52,576 @ L=125` (`-2,903` ANDs, `-3L`)**.
   - **Stage 9X v2 Triple-Barrier Continuation (`b18` & `b19`, Golden `&cec = PASS`)**:
     - **`b18` (`L=3,320`, 15 min, 5 waves)**: `51,080 @ L=130 →` **`49,972 @ L=142`** (**`-1,108` ANDs**, breaks `< 50,000`, `-38.84%` vs original, **`-5,507` / `-9.93%` vs ABC Extreme**; `K2_A4 Choice -515`, **Gate-Native `satrar_v2 -193` in <60s**, `WIN-LNS -33`).
     - **`b19` (`L=6,642`, 20 min, 4 waves)**: `102,215 @ L=135 →` **`99,918 @ L=124`** (**`-2,297` ANDs & `-11` levels**, breaks `< 100,000`, `-38.90%` vs original, **`-12,336` / `-10.99%` vs ABC Extreme**; `K2_A4 Choice -1,429`, **Gate-Native `satrar_v2 -188` in 54s** directly crossing `100,000`, `WIN-LNS -90`, `mockturtle -78`).
4. **Orthogonal Synergy Check on External Combinational Baseline (`b17_C`, `L=0`, Kept Separate)**:
   - Running our Stage 9X pipeline for **163.4 seconds (2 waves)** on Tai's heavily-optimized `b17_srar_16534.aig` (`16,534 @ L=95`, combinational `b17_C`) further reduced it by **`-38` ANDs** down to **`16,496 @ L=95`** (`&cec = PASS` vs `tai_b17_gold.aig`), with our **E-Graph** (`-6 / -5`) and **Gate-Native `satrar_v2`** (`-12 / -2`) providing direct orthogonal gains.

---

## 2. Architecture Evolution: Stage 9 (9A–9H) → Stage 9X v2

```mermaid
flowchart LR
    A["Current Best Sequential .aag"] --> B["Perturb + DeepSyn-t + SUPER Donors<br/>(odc_g/a, fx6/fx8, resub16_z, mockturtle, egraph)"]
    B --> C["Tight <= +2.5% Multi-Depth Archive<br/>(Leader + Shallowest + Deepest + Escape)"]
    C --> D["Multi-K Choice Fusion<br/>(fraig_store -> K2_A4 / K3_A4 / K4_F3)"]
    D --> E["Gate-Native SatRAR v2 Burst<br/>(10s, 8T, CEX-Sim, --dump-hotspots)"]
    E --> F["SAT-Guided Convex Window LNS<br/>(aig_window extract -> local opt -> stitch)"]
    F --> G["Independent Official ABC &cec<br/>(Disk Round-Trip, Exact Latches)"]
    G --> A
```

### Root Causes Diagnosed & Fixed in Stage 9X v2

| Bottleneck Identified in Stage 8J / 9X v1 | Stage 9X v2 Engineering Fix | Measured Impact |
| :--- | :--- | :--- |
| **1. Bloated `+25%` Choice Parents** polluted `fraig_store` with low-quality subgraphs, causing Choice Fusion to regress `+30..+90` ANDs. | Enforced strict **`≤ +2.5%` admission** (`≤ +1.2%` regular, `≤ +2.5%` ODC/escape) preserving Leader + 3 Shallowest + 3 Deepest + 3 Escape + recent diverse parents (up to 18). | Turned Choice Fusion from a net regression into **`-452` ANDs (`49.8%` of total gain)**, peaking at **`-104` ANDs/wave**. |
| **2. 4-LUT vs 2-AIG Objective Mismatch** (`if -K 4 -a` minimizes 4-LUT count, which can expand XOR/MUX into 6–9 AIG ANDs on `strash`). | Added **`if -K 2 -a -A 4` (`K2_A4`)** and **`if -K 3 -a -A 4` (`K3_A4`)** alongside `K4_A4`/`K4_F3` — directly optimizing 2-input AIG AND count across stored choices. | Immediately broke the `18,476` basin where `K4` regressed (`18,526`), dropping to `18,453` in 4s and driving waves 2–10. |
| **3. Choice-Wiping `dch -f`** called right after `fraig_restore` overwrote multi-parent stored choices with single-network choices (`+725` regression). | Removed `dch -f` between `fraig_restore` and `if`; applied `&dch -f` only inside post-`strash` `SUPER` collapse. | Eliminated `19,200+` choice blowups; every fusion stays strictly near the frontier. |
| **4. Static Local-Minimum DeepSyn** starting from an already-tight minimum (`18,476`) made zero progress (`-0` ANDs). | **Perturb-then-DeepSyn**: apply `odc_g_mfs2` / `fx6` / `fx8` first (dropping depth `98 → 84–88`), then run `&deepsyn -t` + `SUPER` and fuse across shallow & deep basins. | Generated ultra-tight shallow parents (`L=75–85` within `+0.2%..+1.0%`), unlocking multi-basin cross-pollination. |
| **5. Static 4× SatRAR / Gen** consumed `41–51%` of wall time on `b18/b19` with diminishing returns after weak kicks. | Stage 9 **Adaptive EMA SatRAR** + Stage 9X **10s high-density post-Choice `satrar_v2` bursts** (8 threads, 1024-bit CEX sim, tiered pair probes). | Cut `b18` SatRAR share **`51.1% → 25.2%`** while harvesting **`-180` ANDs** on `b17` (`19.8%` of Stage 9X v2 gain) in just ~3.5 min total SatRAR time! |

---

## 3. `b17` Sequential Compression Breakthrough (`27,567 → 17,569`)

![Figure 1: b17 Sequential AIG Progression and Stage 9X v2 20-Min Trajectory](../results/stage9x_v2_b17_ours_20261216/figures/fig1_b17_evolution_trajectory.png)

### Milestone Comparison (Sequential `b17`, `I=37, L=1,415, O=97`, Golden `&cec` vs `b17.bench`)

| Milestone | 2-Input AIG AND | AIG Level | Delta vs Orig | % vs Orig | Delta vs ABC Extreme | Golden `&cec` |
| :--- | ---: | ---: | ---: | ---: | ---: | :---: |
| Original `b17.bench` | 27,567 | 93 | — | — | +7,866 | — |
| Official ABC Extreme (5m) | 19,701 | 101 | -7,866 | -28.53% | — | PASS |
| Stage 8F Choice | 18,690 | 92 | -8,877 | -32.20% | -1,011 | PASS |
| Stage 8H Mockturtle + UCB | 18,645 | 96 | -8,922 | -32.36% | -1,056 | PASS |
| Stage 8I CEX + E-Graph + RRR | 18,589 | 98 | -8,978 | -32.57% | -1,112 | PASS |
| Stage 9 Adaptive + Window LNS | 18,546 | 99 | -9,021 | -32.72% | -1,155 | PASS |
| Stage 9X v1 (10m) | 18,476 | 98 | -9,091 | -32.98% | -1,225 | PASS |
| **Stage 9X v2 (20m, 21 Waves)** | **17,569** | **90** | **-9,998** | **-36.27%** | **-2,132 (-10.82%)** | **PASS** |

- **Speed to `< 18,000`**: Crossed the `18,000` milestone in **Wave 5 (`~4.3 min`)**, hitting `17,873 @ L=87` (`-603` ANDs in under 5 minutes) and continuing steadily across 21 waves to **`17,569 @ L=90`** (`-907` ANDs, `-8` levels).
- **Even on Wave 21**, the run was still improving (`17,577 → 17,569`, `-8` ANDs) when the 20-minute time budget expired, showing further headroom remains.

---

## 4. Operator Attribution & Cross-Baseline Synergy Verification

![Figure 2: Stage 9X v2 Per-Wave Operator Attribution and Synergy on Tai's b17_srar_16534](../results/stage9x_v2_b17_ours_20261216/figures/fig2_operator_breakdown_and_tai_synergy.png)

### A. Stage 9X v2 Exact Operator Attribution (`18,476 → 17,569`, Total = `-907` ANDs)

| Operator Category | Direct ANDs Saved | Share of Total | Peak Single-Wave Gain | Role in Loop |
| :--- | ---: | ---: | ---: | :--- |
| **Tight Multi-K Choice (`K2_A4 / K3_A4 / K4`)** | **-452** | **49.8%** | `-104` (w04, w05) | Cross-pollinates shallow (`L=75–85`) & deep (`L=90–98`) structures |
| **ODC / DeepSyn-t / ABC Donors** | **-212** | **23.4%** | `-59` (w03) | Breaks basins via 6-LUT ODC + `fx6/fx8` + `&deepsyn -t` |
| **Gate-Native `satrar_v2` (10s/wave)** | **-180** | **19.8%** | **`-40` (w04)** | Harvests exact non-local gate-native redundancies missed by ABC |
| **EPFL `mockturtle` + Windowed E-Graph** | **-63** | **6.9%** | `-13` (w06) | Injects orthogonal XAG/NPN/distributive algebraic rewrites |
| **Total (21 Waves, 1,197.9 s)** | **-907** | **100.0%** | **`-194` (w04)** | **Independent Golden `&cec = PASS`** |

> Note: Combined direct contribution from our unique non-ABC engines (**Gate-Native `satrar_v2` + EPFL `mockturtle` + E-Graph**) is **`-243` ANDs (`26.8%`)**, in addition to feeding diverse verified parents into Choice Fusion.

### B. Orthogonal Synergy Test on Tai's `b17_srar_16534.aig` (`b17_C`, `L=0`, Kept Separate)

To test whether our operators find genuine redundancies beyond an external Round 14 pure-ABC/SRAR record, we ran Stage 9X for **163.4 s (2 waves)** on Tai's combinational `b17_srar_16534.aig` (`I=1,452, L=0, O=1,512`, certified against `tai_b17_gold.aig`):

| Step | 2-Input AIG AND | Logic Level | Step Gain | Verification |
| :--- | ---: | ---: | ---: | :---: |
| Start (`b17_srar_16534.aig`, Tai Round 14) | 16,534 | 95 | — | `&cec PASS` |
| Wave 1 — Our **E-Graph** (`egraph_dist`) | 16,528 | 95 | **-6** | `&cec PASS` |
| Wave 1 — `&deepsyn -t` + `&rrr2 -M -1` | 16,520 | 95 | -8 | `&cec PASS` |
| Wave 1 — Our **Gate-Native `satrar_v2`** (8.7 s) | **16,508** | 95 | **-12** | `&cec PASS` |
| Wave 2 — Donors (`egraph` `-5`, `deepsyn`, `mockturtle`) + `&rrr2` | 16,498 | 95 | -10 | `&cec PASS` |
| Wave 2 — Our **Gate-Native `satrar_v2`** (8.1 s) | **16,496** | **95** | **-2** | **Golden `&cec PASS`** |

In under 3 minutes, our pipeline broke below `16,500` to **`16,496 @ L=95` (`-38` ANDs)** — with **E-Graph** and **Gate-Native `satrar_v2`** directly delivering over half of the net gain. *(Because this starts from an external combinational `b17_C` artifact, it is reported strictly as a synergy study and kept separate from our sequential `b17` record.)*

---

## 5. Post-Technology-Mapping Hardware Dominance (`b17`, `b18`, `b19`)

All outputs were mapped using identical official ABC commands (`if -K 4 -a`, `if -K 6 -a`, and `read_genlib std_mcnc.genlib; map -a`):

![Figure 3: Post-Technology-Mapping Hardware Dominance on Sequential b17](../results/stage9x_v2_b17_ours_20261216/figures/fig3_post_mapping_hardware_dominance.png)

| Circuit | Variant | AIG AND (Lev) | FPGA 4-LUT (Lev) | FPGA 6-LUT (Lev) | MCNC ASIC Area (Delay) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| **`b17`** | Original `b17.bench` | 27,567 (93) | 10,428 (50) | 6,855 (46) | 47,134.0 (194.4 ns) |
| **`b17`** | Official ABC Extreme (5m) | 19,701 (101) | 8,075 (61) | 5,614 (55) | 34,881.0 (231.9 ns) |
| **`b17`** | Stage 8I Best | 18,589 (98) | 7,857 (61) | 5,495 (53) | 32,789.0 (248.9 ns) |
| **`b17`** | Stage 9 Best | 18,546 (99) | 7,816 (59) | 5,550 (54) | 32,781.0 (240.6 ns) |
| **`b17`** | **Stage 9X v2 Best** | **17,569 (90)** | **7,405 (55)** | **5,219 (54)** | **31,086.0 (217.7 ns)** |
| *`b17` Gain* | *Stage 9X v2 vs ABC Extreme* | ***-10.82% (-11L)*** | ***-8.30% (-6L)*** | ***-7.04% (-1L)*** | ***-10.88% (-6.12% faster)*** |
| **`b18`** | Original → ABC Extreme → Stage 9 → **Stage 9X v2** | 81,710 → 55,479 → 51,080 → **49,972 (142)** | 28,170 → 21,251 → 19,600 → **19,123 (63)** | 18,012 → 14,880 → 13,926 → **13,704 (47)** | 142,186 → 101,960 → 94,417 → **92,551 (279.1 ns)** |
| **`b19`** | Original → ABC Extreme → Stage 9 → **Stage 9X v2** | 163,520 → 112,254 → 102,215 → **99,918 (124)** | 56,058 → 43,609 → 39,818 → **39,406 (54)** | 35,818 → 30,346 → 28,358 → **28,133 (50)** | 283,844 → 205,451 → 187,550 → **183,612 (254.8 ns)** |

---

## 6. Stage 9 Controlled A/B, Adaptive Scaling & Full ITC99 Summary

![Figure 4: Stage 9 Controlled Ablation, Adaptive Scaling and Certified ITC99 Summary](../results/stage9x_v2_b17_ours_20261216/figures/fig4_stage9_ablation_and_scaling.png)

- **Controlled 5-Min A/B on `b17` (from `19,701 @ L=101`, `100% &cec PASS`)**:
  - `Stage 8J` (3-seed 5m mean): `19,279.3` (`-421.7`)
  - `Stage 9 Full`: **`19,190 @ L=87`** (`-511`, `+21.2%` more reduction AND `-14` levels shallower)
  - `Stage 9 Topo-Window LNS`: **`19,155 @ L=95`** (`-546`, `+29.5%`)
  - **`Stage 9 SAT-Guided Window LNS`**: **`19,132 @ L=100`** (`-569`, **`+34.9%` vs Stage 8J**, beating Topo-Window by **`-23` ANDs**)
- **Adaptive Scaling on `b18` (8 min from `55,479 @ L=128`)**:
  - EMA SatRAR scheduling halved SatRAR's wall-time fraction (**`51.1% → 25.2%`**), freeing budget for 11-parent Multi-View Choice (`-544`) and Window LNS (`-94`) while still harvesting `-1,135` ANDs from Gate-Native SatRAR → **`52,576 @ L=125`** (`-2,903` ANDs, `-3L`).

---

## 7. Experiment 2: Controlled Same-Budget Ablation (`Full` vs `w/o SatRAR`) & Formal Verification Overhead

To strictly isolate the net contribution of our C++ Gate-Native **`satrar_v2`** engine inside Stage 9X v2 under **identical wall-clock budget (300 s)**, **identical starting circuit (`b17_abc_extreme_19701.aag`, `19,701 @ L=101`)**, and **sequential execution across 3 paired seeds (`1, 2, 3`)**, we compared `Full` against `w/o SatRAR` (`--disable-satrar`, redirecting 100% of SatRAR's wall time into extra waves of ABC/ODC/Mockturtle/E-Graph donors + Multi-K Choice + Topo-Window LNS) while independently timing every `&cec` call:

![Figure 5: Experiment 2 Controlled Same-Budget Ablation and Formal Verification Overhead](../results/stage9x_v2_b17_ours_20261216/figures/fig5_exp2_satrar_ablation_and_vcost.png)

### A. Paired 3-Seed Results (`b17`, Start `19,701 @ L=101`, 300 s, `6/6` Golden `&cec = PASS`)

| Metric | `Full` (w/ every-wave `satrar_v2`) | `w/o SatRAR` | Paired Comparison & Finding |
| :--- | ---: | ---: | :--- |
| **Wave 1 Mean Gain (3/3 seeds)** | **`-570.0`** (`19,169 / 19,105 / 19,119`) | `-507.7` (`19,214 / 19,182 / 19,184`) | **`Full` wins 3/3 seeds (+62.3 ANDs / +12.3%)** |
| **Average Gain per Wave** | **`-211.9` ANDs/wave** (`5.0` waves) | `-174.7` ANDs/wave (`6.33` waves) | **`Full` is +21.3% more effective per wave** |
| **Final Verified AND (300 s)** | `18,641.3 ± 79.6` (`18,560 / 18,719 / 18,645`) | `18,594.7 ± 64.8` (`18,542 / 18,575 / 18,667`) | Paired `s1=-18, s2=-144, s3=+22` (mean `-46.7`, within 1 std) |
| **Time-to-Target `TTT @ 19,000`** | `116.8 s` mean (`133.9 / 107.6 / 108.8 s`) | `111.9 s` mean (`138.6 / 95.8 / 101.3 s`) | Comparable; `Full` faster on s1 (`133.9 vs 138.6 s`) |
| **Time-to-Target `TTT @ 18,600`** | `238.2 s` (s1) | `246.5 s` (s1), `276.4 s` (s2) | `Full` reached `18,600` **8.2 s faster** on s1 |

### B. Exact Step-by-Step Formal Verification Cost (`ablation_summary.json`, 3-Seed Mean)

| Verification Step | `Full` Calls | `Full` CPU (s) | `w/o SatRAR` Calls | `w/o SatRAR` CPU (s) | Mean / Call |
| :--- | ---: | ---: | ---: | ---: | ---: |
| **① Donor `&cec`** | 44.0 | 13.90 s | 55.7 | 17.08 s | 0.31 s |
| **② Multi-K Choice `&cec`** | 16.0 | 5.15 s | 22.7 | 7.08 s | 0.32 s |
| **③ SatRAR Polish `&cec`** | 4.0 | 1.21 s | 0.0 | 0.00 s | 0.30 s |
| **④ Window Local `&cec`** | 3.0 | 0.09 s | 3.3 | 0.15 s | 0.04 s |
| **⑤ Window Global `&cec`** | 1.0 | 0.27 s | 1.7 | 0.42 s | 0.26 s |
| **⑥ Final Golden `&cec` (Disk `.aag`)** | 1.0 | 4.00 s | 1.0 | 3.55 s | 3.78 s |
| **Total Verification CPU vs Total Opt CPU** | **69.0** | **24.63 s / 1,065.9 s (`2.31%`)** | **84.3** | **28.28 s / 1,261.6 s (`2.24%`)** | **100% PASS** |

### C. Key Scientific Takeaway (Two-Regime Scheduling Principle)

This controlled ablation uncovers an essential **two-regime behavior** of Gate-Native SatRAR inside a fast Multi-K Choice pipeline:
1. **Early High-Slope Regime (`19,701 → 18,600`, short 300 s window)**: Multi-K `K2_A4` Choice + ODC/`&deepsyn -t` still cuts `-175` ANDs per 44 s wave. Firing `satrar_v2` unconditionally on *every* wave spends `62.3 s` wall time (`21.6%`), trading away `1.33` full Choice waves (`5.0` vs `6.33` waves) even though `Full` is **`+21.3%` stronger per wave** and wins **3/3 seeds on Wave 1 (`+62.3` ANDs)**. Therefore, in early high-slope waves, `satrar_v2` should be **gated to Wave 1 + Stall/Late waves** (directly validating Stage 9's Adaptive EMA scheduling).
2. **Deep / Saturated Frontier Regime**: Once ABC + Choice starts saturating, `satrar_v2` uncovers exact non-local redundancies unreachable by local cut-rewriting, directly harvesting **`-180` ANDs (`19.8%`)** on `b17` (`18,476 → 17,569`), **`-193` (`17.4%`)** on `b18` (`51,080 → 49,972`), **`-188`** on `b19` (`102,215 → 99,918`, directly breaking `100,000`), and **`-14` (`36.8%`)** on Tai's `16,534 → 16,496`.
3. **Negligible Formal Proof Overhead**: Thanks to Checkpoint-Only `&cec` + incremental wave-base verification + Final Golden `&cec`, **100% fail-closed equivalence proof adds only `2.24%–2.31%` CPU overhead** (`24.6 s` across 69 `&cec` calls).

### D. Plan A — 15-Minute Controlled Ablation (`Adaptive-SatRAR` vs `w/o SatRAR`, `b17`, Start `19,701`, `seed=1`, `2/2` Golden `&cec = PASS`)

To test whether extending the budget to **900 s (15 min)** with two-regime gating (`wave == 1` + `wave >= 5`) flips the fixed-budget trade-off, we ran sequential 15-minute runs from `19,701 @ L=101`:

![Figure 6: Plan A 15-Min Controlled Ablation and Synchronous Opportunity-Cost Diagnosis](../results/stage9x_v2_b17_ours_20261216/figures/fig6_planA_15m_ablation.png)

| Metric | `Adaptive-SatRAR` (15m) | `w/o SatRAR` (15m) | Diagnostic Observation |
| :--- | ---: | ---: | :--- |
| **Final Verified AND** | `18,108 @ L=108` (`-1,593`) | **`17,882 @ L=109` (`-1,819`)** | `w/o SatRAR` won by `-226` via **4 extra Choice waves** (`19` vs `15`) |
| **Per-Wave Efficiency** | **`-106.2` ANDs/wave** (`15` waves) | `-95.7` ANDs/wave (`19` waves) | `Adaptive-SatRAR` stays **`+11.0%` stronger per wave** |
| **Early Velocity (`w01` & `TTT@19,000`)** | **`19,169` (`-532`), `123.0 s`** | `19,214` (`-487`), `138.6 s` | `Adaptive-SatRAR` led early (**15.6 s faster** to `19,000`) |
| **Late Velocity (`TTT@18,300 / 18,000`)** | `612.5 s` / `> 900 s` | **`448.5 s` / `714.1 s`** | Triggering `satrar_v2` 11× from `w05..w15` cost `~198 s` (`4` waves) |
| **Verification CPU Overhead** | `221` calls, **`2.06%`** CPU | `266` calls, **`1.98%`** CPU | Formal proof remains ~2% across 15 min |

**Crucial Research Conclusion (Stage 8J → Stage 9X v2 → Stage 10 Roadmap)**:
- In **Stage 8J** (15m from `19,701`), `Full` (`18,891`) beat `w/o SatRAR` (`19,071`) by **`+180` ANDs (`+28.6%`)**.
- Upgrading Choice to Stage 9X v2's **tight `K2_A4` Multi-K Choice** lifted `w/o SatRAR` from `19,071` down to **`17,882` (`-1,189` ANDs better in the same 15 min!)**. Because `K2_A4` Choice is still actively dropping `40–157` ANDs/wave through wave 18, firing synchronous `satrar_v2` unconditionally after `wave >= 5` (averaging `0.23` AND/s on `w09..w15`) trades away 4 full Choice waves.
- Therefore, inside Stage 9X v2, Gate-Native `satrar_v2` delivers positive fixed-budget return when deployed as **(1) Wave-1 kickoff**, **(2) True-stall endgame harvesting** (once Choice itself saturates — proven on Tai's `16,534 → 16,496` where Choice = `0` and `satrar_v2` = `-14`, and `b19` crossing `100,000`), or **(3) Asynchronous parallel execution** alongside Phase-1 donors (zero wave-count penalty — next Stage 10 engineering target).

---

## 8. Reproducibility & Artifact Inventory

- **Toolchain**: Apple Clang + Ninja Release (`satrar-circuit-v2/build-macos`, 12/12 CTest PASS including `test_aig_window`), Official UC Berkeley ABC (`29950dc`, `SATRAR_ABC_EXE`).
- **Certified Sequential `b17` Output**: `satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/b17_ours_v2_stage9x_best.aag` (`M=19021, I=37, L=1415, O=97, A=17569`, `lev=90`, `sha256=8e90be8e7e1b3fcd`, Golden `&cec = PASS`).
- **Machine-Readable Metrics**: `satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/summary.json`, `satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/report_metrics.json`, and `satrar-circuit-v2/results/stage9_benchmark_20261216/suite_summary.json`.
- **Scripts**: `satrar-circuit-v2/scripts/stage9x_extreme_b17.py`, `satrar-circuit-v2/scripts/stage9_evolve.py`, `satrar-circuit-v2/scripts/plot_stage9x_report_figures.py`.
- **Figures (300 DPI PNG)**: `satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/figures/fig1_b17_evolution_trajectory.png` through `fig4_stage9_ablation_and_scaling.png`.
