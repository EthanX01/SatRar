# SatRAR circuit V2

`GateNet`, `SolverSession`, and `GateRules` implement gate-native fault propagation and SatRAR search. `EquivalenceChecker` uses ABC `&cec` to certify rewrites.

The AIG reader and rewriter derive from `../satrar-cpp`. The SAT kernel, fault miter, and search are gate-native. See the [device-specific build and verification commands](../docs/GIT_WORKFLOW.md#本機建置與驗證), [optimization roadmap](docs/OPTIMIZATION_ROADMAP.md), and [implementation status](docs/V2_STATUS.md).

```powershell
cmake -S satrar-circuit-v2 -B satrar-circuit-v2/build-msvc -G "Visual Studio 17 2022" -A x64
cmake --build satrar-circuit-v2/build-msvc --config Release
ctest --test-dir satrar-circuit-v2/build-msvc -C Release --output-on-failure
```

The Visual Studio build shown above produces `build-msvc/Release/satrar_v2.exe`. The handoff workflow also documents an independent Ninja build with `SATRAR_BUILD_CADICAL=OFF` and the ABC executable location.

```text
read tests/fixtures/paper/fig1.aag
fault_ma pin 13 0 sa1
fault_ma dom 13 sa0 trial -4
rar_verify 13 0 sa1 wire 10
rar_apply 0 results/fig1-rewritten.aag 10
```

Signed integers in the shell are AIG variable numbers: `4` forces variable 4 true, `-4` forces it false.

An interactive terminal shows the `satrar_v2>` prompt. Piped input keeps the existing batch format. Quote AAG paths that contain spaces.

Use `rar_search` to list alternatives or `rar_verify` to list and check them. Both show the target pin and source, the counts of wire, gate, and subcircuit candidates, and each candidate's attachment output and replacement expression. `v15` denotes positive AIG variable 15 and `~v11` denotes the complement of variable 11. For example, `at_output=v15 replacement=(v15 AND ~v11)` means to add an AND wrapper at output 15 with the complemented variable 11 as its other input. The candidate key remains available for batch scans. `fault_ma` reports assignments and `fault_exact` reports detectability.

`rar_optimize` searches and rewrites native BENCH revisions. Use `--alternatives wire` for Wire RAR, or `--alternatives both --gate-search shallow-only` and `--alternatives both --gate-search tiered` to compare the shallow budget with adaptive deep probes. `--no-projection-cache` and `--no-zero-lookahead` disable those optimizations for comparisons. With `--policy lookahead2`, a reserved zero-gain first step can lead to a positive two-step path. Each step requires separate addition and removal proofs. The optimizer checks the reloaded BENCH against the original before publishing a checkpoint. The `.rounds.tsv` stage column records which search pass first emitted each accepted move, and the log includes checkpoint timestamps.
