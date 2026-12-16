# SatRAR (`EdaLab`)

Gate-native C++ implementation of **SatRAR** (*Wu, Lin, Huang, and Huang, ASP-DAC 2009*) and an end-to-end **AIG-native evolutionary logic optimization framework** combining gate-native redundancy addition/removal, CEX-guided bit-parallel simulation, EPFL `mockturtle` cross-representation kicks, Windowed Boolean E-Graph saturation, Choice Network crossover, and partitioned multi-threaded randomized transduction.

All active development lives in [`satrar-circuit-v2`](satrar-circuit-v2/) (`satrar-v4` integration line / `work/stage8-aig-native-satrar`).

## Repository Layout

| Directory / File | Description |
| :--- | :--- |
| `satrar-circuit-v2/` | **Active tree.** Gate-native SatRAR (`GateNet`, `SolverSession`, `GateRules`), native BENCH & sequential AIGER (`.aag`) optimizer, 1024-bit CEX-guided `CircuitSim`, disjoint-cone batch commit, standalone structural kick tools (`tools/`), evolutionary pipelines (`scripts/`), unit/CEC tests (`tests/`), and certified benchmark outputs (`results/`). |
| `satrar-cpp/` | Legacy clause-based SatRAR implementation and ITC99 benchmark inputs (`benchmarks/inputs/itc99/`). Unchanged by active `satrar-circuit-v2` work. |
| `satrar-v3/` | Legacy tree (frozen). |
| `AGENTS.md` | Durable project invariants, verification rules, and cross-tool handoff protocol. |
| `docs/GIT_WORKFLOW.md` | Checkout, build, branch, and cross-device handoff workflow. |

## Core Invariants & Verification

1. **Gate-Native SAT Reasoning**: Search, mandatory assignments, and redundancy evidence run strictly through `GateNet`, `SolverSession`, and `GateRules` (no CNF encoder, MiniSat, or CaDiCaL inside SatRAR).
2. **Strict Combinational-Boundary Equivalence**: Every published checkpoint and final `.bench` / sequential `.aag` output is reloaded from disk and independently certified by official **UC Berkeley ABC `&cec`** (`SATRAR_ABC_EXE`) against the original circuit, preserving exact PI order, PO order, and AIGER latch `(Q, D, init)` correspondence (no sequential retiming or `&sresub`).
3. **Immutable-Revision Projection Isolation**: Dominator projections and mandatory assignments are never cached across circuit revisions.

## Certified ITC99 Benchmark Progression (2-Input AIG AND Count)

Every result below was verified end-to-end (`Networks are equivalent.`) against the original ITC99 `.bench` via official UC Berkeley ABC (`29950dc`) `&cec` on Apple Silicon macOS with exact latch counts (`b17`: 1,415, `b18`: 3,320, `b19`: 6,642):

| Benchmark | Original AIG | Official ABC Extreme (5m) | Stage 8I Best | **Stage 9X v2 All-Time Best** | Reduction vs Orig | Improvement vs ABC Extreme | Golden `&cec` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | :---: |
| **`b17`** | 27,567 (L=93) | 19,701 (L=101) | 18,589 (L=98) | **17,569** (L=90) *(20m)* | **-36.27%** | **-2,132 (-10.82%)** | **PASS** |
| **`b18`** | 81,710 (L=132) | 55,479 (L=128) | 51,121 (L=130) | **49,972** (L=142) *(15m)* | **-38.84%** | **-5,507 (-9.93%)** | **PASS** |
| **`b19`** | 163,520 (L=138) | 112,254 (L=111) | 102,272 (L=135) | **99,918** (L=124) *(20m)* | **-38.90%** | **-12,336 (-10.99%)** | **PASS** |

### Stage 9 & Stage 9X Highlights (Adaptive Budget + Tight Multi-K Choice + SAT-Guided Window LNS)

- **Full Reports & 300 DPI Figures**:
  - Technical Report: [`satrar-circuit-v2/docs/STAGE9_STAGE9X_REPORT.md`](satrar-circuit-v2/docs/STAGE9_STAGE9X_REPORT.md) & [`figures/`](satrar-circuit-v2/results/stage9x_v2_b17_ours_20261216/figures/) (`fig1`–`fig4`)
  - Detailed Engineering Progress Report (Dec 9 – Dec 16): [`satrar-circuit-v2/docs/PROGRESS_REPORT_20261209_20261216.md`](satrar-circuit-v2/docs/PROGRESS_REPORT_20261209_20261216.md)
- **Stage 9X v2 Triple-Barrier Breakthrough (All Golden `&cec = PASS`, Exact Latches Preserved)**:
  - **`b17` (`L=1,415`)**: `18,476 → 17,569 @ L=90` (**`-907`** in 20m; `-36.27%` vs orig; **dominates ABC Extreme on all 8 post-mapping metrics** including 4-LUT `7,405 (-8.3%)`, 6-LUT `5,219 (-7.0%)`, MCNC ASIC `31,086 (-10.9%) @ 217.7ns (-6.1% faster)`).
  - **`b18` (`L=3,320`)**: `51,080 → 49,972 @ L=142` (**`-1,108`** in 15m, **breaks `< 50,000`**; 4-LUT `19,123 (-10.0%)`, MCNC ASIC `92,551 (-9.2%) @ 279.1ns`, faster than ABC `280.4ns`; Gate-Native `satrar_v2` harvested `-193` ANDs in <60s).
  - **`b19` (`L=6,642`)**: `102,215 → 99,918 @ L=124` (**`-2,297`** in 20m, **breaks `< 100,000` & cuts depth `-11` levels** vs Stage 9 / `-14` levels vs orig; 4-LUT `39,406 (-9.6%)`, MCNC ASIC `183,612 (-10.6%)`; Gate-Native `satrar_v2` harvested `-188` ANDs in 54s and directly crossed `100,000`).

- **Controlled 5-min A/B on `b17` (start `19,701 @ L=101`, 100% `&cec = PASS`)**:
  - Stage 8J 5m mean: `19,279.3` (`-421.7`)
  - Stage 9 `full`: **`19,190 @ L=87`** (`-511`, **-14 levels shallower** than ABC Extreme!)
  - Stage 9 `topo_window_only`: **`19,155 @ L=95`** (`-546`, `+29.5%` vs Stage 8J)
  - **Stage 9 `sat_window_only`**: **`19,132 @ L=100`** (`-569`, **`+34.9%` faster net compression than Stage 8J**, beating Topo-Window by `-23` ANDs!)
- **Adaptive SatRAR Rebalancing on `b18` (8m from `55,479 @ L=128`)**: Slashed SatRAR wall-time share from **51.1% → 25.2%** while still harvesting **-1,135 ANDs** from Gate-Native SatRAR, **-544** from 11-parent Multi-View Choice (`div=0.84–0.86`), and **-94** from Window LNS → **`52,576 @ L=125`** (`-2,903` ANDs & shallower than ABC Extreme in <8 min).
- **12/12 CTest Suite**: Includes new `test_aig_window` verifying Node-ID-invariant structural fingerprinting, convex sequential-safe window extract/stitch, latch `(Q, D, init)` preservation, and official ABC `&cec`.

### Post-Mapping Hardware Verification & Multi-Suite Generalization (Stage 8J Final Suite)

- **Post-Technology Mapping** (MCNC ASIC `map -a`, FPGA `if -K 4 -a` / `if -K 6 -a`): Stage 8I reduces FPGA 4-LUTs by **24.7%–30.4%**, 6-LUTs by **19.8%–22.6%**, and ASIC standard-cell area by **30.4%–33.9%** (**-6.0% to -8.6%** beyond ABC Extreme), while Stage 8J Depth-Guarded strictly dominates ABC Extreme in both AIG area and depth on all three circuits.
- **Same-Time Ablation (`b17`, 15m from 19,701)**: `Stage 8J Full` (`18,891`, `-810`) outperforms `Pure ABC` (`19,050`, `-651`, **+24.4%** more net reduction), `w/o SatRAR` (`19,071`, `-630`, **+28.6%**), and `w/o MT+EGraph` (`18,966`, `-735`).
- **3-Seed Stability (`b17`, 5m × 3 seeds)**: `19,279.3 ± 32.6` (`CV = 0.17%`, 3/3 `&cec = PASS`).
- **6-Circuit Multi-Suite Generalization (60s, 6/6 `&cec = PASS`)**: Beats strong Pure ABC on all 6 unseen circuits — ITC99 `b14` (`-2.90%`), `b15` (`-3.79%`); ISCAS85 `c3540` (`-0.12%`), `c7552` (`-0.41%`); EPFL `arbiter` (**`-15.79%`**, `-537` ANDs) and `mem_ctrl` (**`-32.14%`**, `-7,334` ANDs).
- **Publication Figures (300 DPI PNG)**: See [`satrar-circuit-v2/results/final_report_20261215/figures/`](satrar-circuit-v2/results/final_report_20261215/figures/) (`fig1`–`fig8`).

See [`satrar-circuit-v2/README.md`](satrar-circuit-v2/README.md) for detailed architecture, build instructions, CLI usage, and full Stage 8J evaluation tables.
