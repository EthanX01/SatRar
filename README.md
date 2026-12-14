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

| Benchmark | Original AIG | Official ABC Extreme | Stage 8F (Choice) | Stage 8G (P1+P2+P3) | Stage 8H (`mockturtle`+UCB1) | **Stage 8I (Dir#2 + E-Graph + `&rrr`)** | Reduction vs Orig | Improvement vs ABC Extreme | Golden `&cec` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |
| **`b17`** | 27,567 | 19,701 | 18,690 | 18,672 | 18,645 | **18,589** (lev 98) | **-32.57%** | **-1,112** | **PASS** |
| **`b18`** | 81,710 | 55,479 | 52,120 | 51,470 | 51,341 | **51,121** (lev 130) | **-37.44%** | **-4,358** | **PASS** |
| **`b19`** | 163,520 | 112,254 | 104,949 | 103,259 | 102,786 | **102,272** (lev 135) | **-37.46%** | **-9,982** | **PASS** |

See [`satrar-circuit-v2/README.md`](satrar-circuit-v2/README.md) for detailed architecture, build instructions, CLI usage, and how to reproduce Stage 8H / Stage 8I runs.
