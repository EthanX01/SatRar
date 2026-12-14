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
  - Supports both dominator `sa0` and `sa1` polarities and direct redundancy removal (`--direct-redundancy`).
- **`AigRewrite` & `Optimizer`**:
  - Sparse 2-input AIG overlay with online strashing, O(1) associative strash probing, exact fanout maintenance, cycle rejection, and cascading collapse.
  - Lock-free multi-threaded pin-batch search (`--threads 8`), adaptive batch sizing (`--adaptive-batch`), and **Disjoint-Cone Multi-Move Batch Commit** (`--max-batch-commit 8`, verifying disjoint `TFO`/`TFI`/`affectedVariables` before merging multiple positive-gain moves into one sparse rewrite & rebuild).
  - Checkpoint-only ABC `&cec` certification (`--checkpoint-only-cec`, default) with automatic rollback to the last certified circuit on failure; pass `--step-cec` for strict per-step addition/removal `&cec`.

### 2. Orthogonal Structural Kick Tools (`tools/`)
Both standalone C++17 tools preserve the exact sequential `.aag` combinational boundary (PI order, PO order, Latch `(Q, D, init)`, and symbol table), and every output is verified by official ABC `&cec`:
- **`tools/mockturtle_kick.cpp`**: Direct AIG-lift orthogonal structural kicks built on header-only [EPFL `mockturtle`](https://github.com/lsils/mockturtle):
  - `win_exact`: Exact 4-NPN cut rewriting + Boolean Bi-Decomposition refactoring + Window Rewriting.
  - `xag_npn`: Direct AIG $\to$ XAG exact 4-NPN + XAG resubstitution $\to$ AIG.
  - `xmg_npn`: Direct AIG $\to$ XMG (XOR + Majority) exact 4-NPN + XMG algebraic rewriting + XMG resub $\to$ AIG.
  - `mig_alg`: Direct AIG $\to$ MIG exact 4-NPN + MIG algebraic rewriting + MIG resub2 $\to$ AIG.
- **`tools/egraph_kick.cpp`**: Zero-dependency Windowed Boolean Equality Saturation (inspired by *E-Syn* DAC'24, *E-morphic* DAC'24/25, and *BoolE* DAC'25) over `{AND, OR, NOT, XOR, MUX}` with Union-Find congruence closure, associativity/commutativity, bidirectional distributivity, De Morgan, BoolE XOR/MUX recognition & factoring, and global-strash-aware extraction (`egraph_area` / `egraph_kick`).

### 3. Evolutionary Optimization Pipelines (`scripts/`)
- **`scripts/stage8g_evolve.py`**: Parallel ABC fast kicks + pre-collapse + Top-2 SatRAR (`--max-pair-probes 16`) + Choice Network (`fraig_store`/`fraig_restore`) + Best-Parent Guard + `&rrr2`.
- **`scripts/stage8h_evolve.py`**: Adds the 4 EPFL `mockturtle` orthogonal kicks, removes slow `deepsyn_I1` timeouts, adds a **UCB1 adaptive kick scheduler** (5-arm parallel slate guaranteeing $\ge 2$ `mockturtle` + $\ge 2$ ABC arms), and upgrades Choice Network to 3 choice-safe extractors (`if4_a`, `if4_mfs2`, `if4_fx`).
- **`scripts/stage8i_dir2_dir3.py`**: Combines **Direction #2** (1024-bit CEX-guided `satrar_v2` + `--max-pair-probes 32` + `--max-batch-commit 8`), **Direction #3A** (`egraph_kick` distributive/XOR/MUX perturbation), **Direction #3B** (8-thread partitioned multi-add randomized transduction via UC Berkeley ABC `&rrr -X 1/-X 2 -Y 1/-Y 2 -J 8`, alternating distance `-Z 0` and level `-Z 1` partitions with exact sequential latch restoration), EPFL `mockturtle` (`win_exact`, `xag_npn`), ABC kicks, and Choice Network crossover.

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

### Evolutionary Pipelines (Stage 8H & Stage 8I)
```bash
SATRAR_ABC_EXE=/path/to/abc \
SATRAR_MOCKTURTLE_KICK=/path/to/mockturtle_kick \
SATRAR_EGRAPH_KICK=/path/to/egraph_kick \
  python3 satrar-circuit-v2/scripts/stage8i_dir2_dir3.py --circuits b17 b18 b19
```

---

## Certified Results Summary (ITC99 Sequential `.aag`)

All final `.aag` circuits are verified end-to-end against `satrar-cpp/benchmarks/inputs/itc99/{b17,b18,b19}.bench` using official UC Berkeley ABC (`29950dc`) `&cec` with exact latch preservation:

| Circuit | Orig AIG | ABC Extreme | Stage 8G | Stage 8H | **Stage 8I Best** | Level | Latches | Reduction vs Orig | Golden `&cec` | Certified Output |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: | :--- |
| **`b17`** | 27,567 | 19,701 | 18,672 | 18,645 | **18,589** | 98 | 1,415 | **-32.57%** | **PASS** | `results/stage8i_dir2_dir3_20261214/b17/b17_stage8i_best.aag` |
| **`b18`** | 81,710 | 55,479 | 51,470 | 51,341 | **51,121** | 130 | 3,320 | **-37.44%** | **PASS** | `results/stage8i_dir2_dir3_20261214/b18/b18_stage8i_best.aag` |
| **`b19`** | 163,520 | 112,254 | 103,259 | 102,786 | **102,272** | 135 | 6,642 | **-37.46%** | **PASS** | `results/stage8i_dir2_dir3_20261214/b19/b19_stage8i_best.aag` |

Additional references: [optimization roadmap](docs/OPTIMIZATION_ROADMAP.md), [implementation status](docs/V2_STATUS.md), and [Git & device handoff workflow](../docs/GIT_WORKFLOW.md).
