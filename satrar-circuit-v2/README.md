# SatRAR Circuit V2 (`satrar-circuit-v2`)

Gate-native **SatRAR** search and **AIG-native evolutionary logic optimizer** supporting both native `.bench` circuits and sequential ASCII AIGER (`.aag`) circuits, certified end-to-end with official UC Berkeley ABC `&cec`.

## Architecture Overview

### 1. Gate-Native Core Engine (`include/satrar/`, `src/`)
- **`GateNet`, `SolverSession`, `GateRules`**: Gate-native propagation and implication learning across AND, NAND, OR, NOR, XOR, XNOR, NOT, and BUF (no CNF encoder or external SAT backend for SatRAR reasoning).
- **`FaultContext` & `MandatoryAssignments`**: Pin-fault and dominator stuck-at-0 / stuck-at-1 mandatory assignment derivation with reconvergence-aware projection (including multi-affected XOR/XNOR handling) and single-revision projection caching.
- **`CircuitSim` (1024-bit Expressive + CEX-Guided Simulation, TCAD'22)**:
  - Words `0..7` (512 bits): uniform random + all-0 / all-1 corner vectors.
  - Words `8..9` (128 bits): biased low-density ($p=0.125$) and high-density ($p=0.875$) vectors for deep control cones.
  - Words `10..11` (128 bits): distance-1 PI flip vectors around random bases.
  - Words `12..15` (256 bits): dynamic `CexPatternBank` ring buffer populated from non-conflicting gate-native BCP probe witnesses and re-simulated cleanly on each new revision (100% sound reject filter).
- **`SatRarEngine`**:
  - 1-literal `SrarWire` and bounded 1024-bit sim-filtered 2-literal `SrarGate` pair probing (`--max-pair-probes N`, gated on `releaseHint >= 2` pins).
  - **Stage 8J Tiered Strash-Ranked Pair Probes (`--tiered-pair-probes`)**: Ranks 2-literal pairs by `(strashHit desc, simPop asc)` via read-only `AigRewrite::strashMap()` and scales probe budget by effective MFFC release (`effRelease==2 -> <=4`, `==3 -> <=8`, `>=4 -> maxPairProbes`). Controlled 3-seed A/B on fresh `b17` (15s) improved mean reduction by **+49.0%** (`228.0 -> 339.7`) and throughput by **2.0×** (`1,483 -> 2,989 q/s`) while cutting pair probes by **67%**.
  - Supports both dominator `sa0` and `sa1` polarities and direct redundancy removal (`--direct-redundancy`).
- **`AigRewrite` & `Optimizer`**:
  - Sparse 2-input AIG overlay with online strashing, O(1) associative strash probing, exact fanout maintenance, cycle rejection, and cascading collapse.
  - Lock-free multi-threaded pin-batch search (`--threads 8`), adaptive batch sizing (`--adaptive-batch`), **Disjoint-Cone Multi-Move Batch Commit** (`--max-batch-commit 8`), and **Stage 8J Stall-Gated Causal Lookahead2** (`--lookahead-stall-rounds K`, keeping high-potential zero-gain pairs with `unlockedMffc >= 4 || newlySingleUse >= 3` and passing `CexPatternBank` into hop-2 children).
  - Checkpoint-only ABC `&cec` certification (`--checkpoint-only-cec`, default) with automatic rollback to the last certified circuit on failure; pass `--step-cec` for strict per-step addition/removal `&cec`.

### 2. Orthogonal Structural Kick Tools (`tools/`)
Both standalone C++17 tools preserve the exact sequential `.aag` combinational boundary (PI order, PO order, Latch `(Q, D, init)`, and symbol table), and every output is verified by official ABC `&cec`:
- **`tools/mockturtle_kick.cpp`**: Direct AIG-lift orthogonal structural kicks built on header-only [EPFL `mockturtle`](https://github.com/lsils/mockturtle):
  - `win_exact`: Exact 4-NPN cut rewriting + Boolean Bi-Decomposition refactoring + Window Rewriting.
  - `xag_npn`: Direct AIG $\to$ XAG exact 4-NPN + XAG resubstitution $\to$ AIG.
  - `xmg_npn`: Direct AIG $\to$ XMG (XOR + Majority) exact 4-NPN + XMG algebraic rewriting + XMG resub $\to$ AIG.
  - `mig_alg`: Direct AIG $\to$ MIG exact 4-NPN + MIG algebraic rewriting + MIG resub2 $\to$ AIG.
- **`tools/egraph_kick.cpp`**: Zero-dependency Windowed Boolean Equality Saturation (inspired by *E-Syn* DAC'24, *E-morphic* DAC'24/25, and *BoolE* DAC'25) over `{AND, OR, NOT, XOR, MUX}` with Union-Find congruence closure, associativity/commutativity, bidirectional distributivity, De Morgan, BoolE XOR/MUX recognition & factoring, and global-strash-aware extraction (`egraph_area` / `egraph_kick`).
- **`tools/aig_window.cpp`** *(Stage 9)*: Zero-dependency C++17 CLI built into CMake (`12/12` CTest via `test_aig_window`) providing:
  - `fingerprint`: Node-ID-invariant recursive topological structural hashing + Jaccard distance matrix $D(A,B)$.
  - `extract`: Convex sequential-safe window extraction (`--mode topo --shift 0.0|0.5` and `--mode sat-guided --scores hotspots.tsv` using `satrar_v2 --dump-hotspots` MFFC + reconvergence + hit density with exact DAG convex closure `fwd(W) ∩ bwd(W)`).
  - `stitch`: Guaranteed-acyclic sequential-safe window stitching with online strashing, topological compaction, and verbatim latch `(Q, D, init)` / symbol preservation.

### 3. Evolutionary Optimization Pipelines (`scripts/`)
- **`scripts/stage8g_evolve.py`**: Parallel ABC fast kicks + pre-collapse + Top-2 SatRAR (`--max-pair-probes 16`) + Choice Network (`fraig_store`/`fraig_restore`) + Best-Parent Guard + `&rrr2`.
- **`scripts/stage8h_evolve.py`**: Adds the 4 EPFL `mockturtle` orthogonal kicks, removes slow `deepsyn_I1` timeouts, adds a **UCB1 adaptive kick scheduler** (5-arm parallel slate guaranteeing $\ge 2$ `mockturtle` + $\ge 2$ ABC arms), and upgrades Choice Network to 3 choice-safe extractors (`if4_a`, `if4_mfs2`, `if4_fx`).
- **`scripts/stage8i_dir2_dir3.py`**: Combines **Direction #2** (1024-bit CEX-guided `satrar_v2` + `--max-pair-probes 32` + `--max-batch-commit 8`), **Direction #3A** (`egraph_kick` distributive/XOR/MUX perturbation), **Direction #3B** (8-thread partitioned multi-add randomized transduction via UC Berkeley ABC `&rrr -X 1/-X 2 -Y 1/-Y 2 -J 8`), EPFL `mockturtle` (`win_exact`, `xag_npn`), ABC kicks, and Choice Network crossover.
- **`scripts/stage8j_evolve.py`**: Reproducible, fail-closed Stage 8J runner featuring relative paths + CLI/env overrides, global deadline clamping, **SHA-256 content-hash Choice parent deduplication**, **Dual Pareto Archive** (`*_stage8j_best.aag` + `*_stage8j_depth_guarded.aag`), level-partitioned `&rrr -Z 1` + `rrr2_X5_Y2` rotation (0 timeouts), tiered strash-ranked pair probes + stall-gated Lookahead2, and non-zero exit if any final golden `&cec` fails.
- **`scripts/stage9_evolve.py`** & **`scripts/stage9_benchmark_suite.py`** *(Stage 9A–9H)*: Full adaptive, diversity-aware & SAT-guided Window LNS pipeline featuring Immutable Snapshot Archive (9A), EMA Adaptive SatRAR Scheduling (9B), 14-slot Stratified Diversity Archive with Node-ID-invariant Jaccard distance (9C), 5-view choice-preserving extractors (`K4/F2/F3/MFS2/IFG4`) + 6-LUT ODC non-monotonic escape (9D), Shifted & SAT-Guided Sequential-Safe Window LNS (9E–9F), SAT-Generated Choice Parents (9G), UCB1 portfolio scheduling (9H), and fixed silent `&rrr -R <seed>` multi-partition transduction.
- **`scripts/stage9x_extreme_b17.py`** *(Stage 9X v2)*: Extreme compression sprint combining tight `≤ +2.5%` multi-depth archive, Perturb-then-`&deepsyn -t`/SUPER donors (`odc_g_mfs2`, `fx6/fx8`, `resub16_zero`, `mockturtle`, `egraph`), Multi-K Choice Fusion (`K2_A4 / K3_A4 / K3_A2 / K4_A4 / K4_F3` — directly optimizing 2-input AIG AND count via 2/3-LUT choice mapping without choice-wiping `dch`), per-wave Gate-Native `satrar_v2` bursts, and SAT-Guided Window LNS.
- **`scripts/final_report_suite.py`** & **`scripts/plot_final_report_figures.py`**: Automated post-mapping hardware evaluation (4-LUT / 6-LUT / MCNC ASIC), same-time Pure ABC & leave-one-out ablations, 3-seed stability, 6-circuit multi-suite generalization, and 8 publication-grade 300 DPI PNG figures (`results/final_report_20261215/figures/`).

---

## Build & Test

### macOS (Clang + Ninja)
```bash
cmake -S satrar-circuit-v2 -B satrar-circuit-v2/build-macos -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DSATRAR_BUILD_CADICAL=OFF
cmake --build satrar-circuit-v2/build-macos -j8

# Run all 11 unit + CEC regression tests (set SATRAR_ABC_EXE to official UC Berkeley abc or yosys-abc)
SATRAR_ABC_EXE=/path/to/abc \
  ctest --test-dir satrar-circuit-v2/build-macos --output-on-failure
```

### Windows (MSVC)
```powershell
cmake -S satrar-circuit-v2 -B satrar-circuit-v2/build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build satrar-circuit-v2/build-msvc --config Release
ctest --test-dir satrar-circuit-v2/build-msvc -C Release --output-on-failure
```

### Standalone Kick Tools (`egraph_kick` & `mockturtle_kick`)
```bash
# Windowed Boolean E-Graph kick (zero external dependencies)
clang++ -O3 -std=c++17 satrar-circuit-v2/tools/egraph_kick.cpp -o egraph_kick

# EPFL mockturtle kick (requires cloning https://github.com/lsils/mockturtle to $MT_DIR)
clang++ -O3 -std=c++17 -DFMT_HEADER_ONLY=1 -DDISABLE_NAUTY -DLIN64 \
  -DABC_NAMESPACE=pabc -DABC_NO_USE_READLINE \
  -isystem "$MT_DIR/include" -isystem "$MT_DIR/lib/kitty" -isystem "$MT_DIR/lib/fmt" \
  -isystem "$MT_DIR/lib/lorina" -isystem "$MT_DIR/lib/parallel_hashmap" \
  -isystem "$MT_DIR/lib/rang" -isystem "$MT_DIR/lib/bill" \
  -isystem "$MT_DIR/lib/percy" -isystem "$MT_DIR/lib/abcsat" \
  satrar-circuit-v2/tools/mockturtle_kick.cpp -o mockturtle_kick
```

---

## Usage Examples

### Interactive Shell / Single-Pin Search
```text
read tests/fixtures/paper/fig1.aag
fault_ma pin 13 0 sa1
fault_ma dom 13 sa0 trial -4
rar_verify 13 0 sa1 wire 10
rar_apply 0 results/fig1-rewritten.aag 10
```

### AIG-Native `rar_optimize` (Direction #2 Settings)
```bash
SATRAR_ABC_EXE=/path/to/abc ./satrar-circuit-v2/build-macos/satrar_v2 rar_optimize \
  --input input.aag --output optimized.aag \
  --policy greedy --threads 8 --batch1 64 --seed 1 \
  --rank-alternatives --adaptive-batch \
  --max-pair-probes 32 --max-batch-commit 8 \
  --checkpoint-every 50 --checkpoint-interval-seconds 40 \
  --checkpoint-only-cec --multi-pass --compact-logs \
  --limit-seconds 60
```

### Evolutionary Pipelines (Stage 8J & Final Evaluation Suite)
```bash
SATRAR_ABC_EXE=/path/to/abc \
SATRAR_MOCKTURTLE_KICK=/path/to/mockturtle_kick \
SATRAR_EGRAPH_KICK=/path/to/egraph_kick \
  python3 satrar-circuit-v2/scripts/stage8j_evolve.py \
    --start-mode abc_extreme --circuits b17 b18 b19

# Run full post-mapping + ablation + 3-seed + 6-circuit generalization suite
python3 satrar-circuit-v2/scripts/final_report_suite.py
```

---

## Certified Results Summary (ITC99 Sequential `.aag`)

All final `.aag` circuits are verified end-to-end against `satrar-cpp/benchmarks/inputs/itc99/{b17,b18,b19}.bench` using official UC Berkeley ABC (`29950dc`) `&cec` with exact latch preservation:

| Circuit | Orig AIG | ABC Extreme (5m) | Stage 8I Best | **Stage 9X v2 All-Time Best** | Latches | Reduction vs Orig | Improvement vs ABC | Golden `&cec` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |
| **`b17`** | 27,567 (L=93) | 19,701 (L=101) | 18,589 (L=98) | **17,569** (L=90) *(20m)* | 1,415 | **-36.27%** | **-2,132 (-10.82%)** | **PASS** |
| **`b18`** | 81,710 (L=132) | 55,479 (L=128) | 51,121 (L=130) | **49,972** (L=142) *(15m)* | 3,320 | **-38.84%** | **-5,507 (-9.93%)** | **PASS** |
| **`b19`** | 163,520 (L=138) | 112,254 (L=111) | 102,272 (L=135) | **99,918** (L=124) *(20m)* | 6,642 | **-38.90%** | **-12,336 (-10.99%)** | **PASS** |

- **Stage 9X v2 Triple-Barrier Breakthrough (All Golden `&cec = PASS`, Disk Round-Trip Verified)**:
  - **`b17`**: `18,476 → 17,569 @ L=90` (`-907` in 20m, `sha256=8e90be8e7e1b3fcd`, `results/stage9x_v2_b17_ours_20261216/b17_ours_v2_stage9x_best.aag`).
  - **`b18`**: `51,080 → 49,972 @ L=142` (`-1,108` in 15m, `sha256=18f04fc76fa9f705`, `results/stage9x_v2_b18_20261216/b18_stage9x_v2_stage9x_best.aag`; 4-LUT `19,123`, 6-LUT `13,704`, MCNC ASIC `92,551 @ 279.1ns`).
  - **`b19`**: `102,215 → 99,918 @ L=124` (`-2,297` in 20m, `-11L` vs Stage 9, `sha256=3668d0536e247e72`, `results/stage9x_v2_b19_20261216/b19_stage9x_v2_stage9x_best.aag`; 4-LUT `39,406 @ L=54`, 6-LUT `28,133`, MCNC ASIC `183,612 @ 254.8ns`).

- **Stage 9 Controlled A/B (`results/stage9_benchmark_20261216/suite_summary.json`, 14/14 `&cec = PASS`)**:
  - `b17` (5m from `19,701`): Stage 8J 5m mean `19,279.3` (`-421.7`) → Stage 9 `full` `19,190 @ L=87` (`-511`, `-14L`) → Stage 9 `topo_window_only` `19,155 @ L=95` (`-546`) → **Stage 9 `sat_window_only` `19,132 @ L=100` (`-569`, `+34.9%` faster net compression than Stage 8J, beating Topo-Window by `-23`)**.
  - `b18` (8m from `55,479`): Adaptive SatRAR dropped SatRAR wall-time share from **51.1% → 25.2%** while still delivering `-1,135` ANDs from SatRAR + `-544` from Multi-View Choice + `-94` from Window LNS → **`52,576 @ L=125`** (`-2,903` ANDs & `-3L` vs ABC Extreme).

### Post-Technology-Mapping Hardware Evaluation (`results/final_report_20261215/phase1_techmap.json`)

| Circuit | Variant | AIG AND (Lev) | FPGA 4-LUT (Lev) | FPGA 6-LUT (Lev) | MCNC ASIC Area (Delay) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| **`b17`** | Original | 27,567 (93) | 10,428 (50) | 6,855 (46) | 47,134 (194.4) |
| **`b17`** | ABC Extreme | 19,701 (101) | 8,075 (61) | 5,614 (55) | 34,881 (231.9) |
| **`b17`** | Stage 8J-DG | 19,289 (**96**) | 8,078 (**57**) | 5,691 (**54**) | 34,156 (**226.7**) |
| **`b17`** | **Stage 8I Best** | **18,589** (98) | **7,857** (61) | **5,495** (53) | **32,789** (248.9) |
| **`b18`** | Original | 81,710 (132) | 28,170 (47) | 18,012 (42) | 142,186 (287.0) |
| **`b18`** | ABC Extreme | 55,479 (128) | 21,251 (51) | 14,880 (41) | 101,960 (280.4) |
| **`b18`** | Stage 8J-DG | 52,133 (**126**) | 19,991 (59) | 14,227 (45) | 96,234 (**274.9**) |
| **`b18`** | **Stage 8I Best** | **51,121** (130) | **19,619** (57) | **13,947** (46) | **94,348** (**278.8**) |
| **`b19`** | Original | 163,520 (138) | 56,058 (47) | 35,818 (41) | 283,844 (279.5) |
| **`b19`** | ABC Extreme | 112,254 (111) | 43,609 (52) | 30,346 (42) | 205,451 (249.8) |
| **`b19`** | Stage 8J Min-Area | 105,031 (131) | 41,093 (56) | 28,901 (47) | 193,188 (**236.2**) |
| **`b19`** | **Stage 8I Best** | **102,272** (135) | **39,843** (57) | **28,408** (51) | **187,704** (257.4) |

### Multi-Suite Generalization (`results/final_report_20261215/phase3b_generalization.json`, 60s, 6/6 `&cec = PASS`)

| Circuit | Suite | Original AIG | Strong Pure ABC | **Stage 8J** | Extra vs ABC | Total vs Orig | `&cec` |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | :---: |
| `b14` | ITC99 | 6,070 | 2,792 | **2,711** | **-2.90%** (-81) | -55.34% | PASS |
| `b15` | ITC99 | 8,448 | 6,651 | **6,399** | **-3.79%** (-252) | -24.25% | PASS |
| `c3540` | ISCAS85 | 1,038 | 858 | **857** | **-0.12%** (-1) | -17.44% | PASS |
| `c7552` | ISCAS85 | 2,074 | 1,224 | **1,219** | **-0.41%** (-5) | -41.22% | PASS |
| `arbiter` | EPFL | 11,839 | 3,401 | **2,864** | **-15.79%** (-537) | -75.81% | PASS |
| `mem_ctrl` | EPFL | 46,836 | 22,819 | **15,485** | **-32.14%** (-7,334) | -66.94% | PASS |

### Same-Time Ablation & 3-Seed Stability (`results/final_report_20261215/`)

- **`b17` 15m Leave-One-Out Ablation** (start `19,701`): `w/o SatRAR` `19,071` (`-630`) < `Pure ABC` `19,050` (`-651`) < `w/o MT+EGraph` `18,966` (`-735`) < **`Stage 8J Full` `18,891` (`-810`)** (**+24.4%** more net reduction than same-time Pure ABC, **+28.6%** over `w/o SatRAR`).
- **`b18` / `b19` Scaling Analysis**: Stage 8J leads same-time Pure ABC in Gen 1 (`+336` / `+347`), after which running 4× SatRAR per generation consumed `41–51%` of total wall time and reduced `&rrr` generations from `9–11` down to `4` (Pure ABC 25m/35m reached `51,327` / `103,807` vs Stage 8J 4-gen `51,796` / `105,031`, while cumulative Stage 8I reached **`51,121` / `102,272`**). Reducing SatRAR invocation cadence to 1× post-Choice on >50k-gate circuits is the next scheduled budget optimization.
- **`b17` 3-Seed Stability** (5m × 3 seeds from `19,701`): `[19248, 19313, 19277]` → **`19,279.3 ± 32.6`** (`CV = 0.17%`, 3/3 `&cec = PASS`).
- **Presentation Figures (300 DPI PNG)**: [`results/final_report_20261215/figures/`](results/final_report_20261215/figures/) (`fig1_system_architecture.png` through `fig8_generalization_and_seeds.png`).

Additional references: [optimization roadmap](docs/OPTIMIZATION_ROADMAP.md), [implementation status](docs/V2_STATUS.md), and [Git & device handoff workflow](../docs/GIT_WORKFLOW.md).
