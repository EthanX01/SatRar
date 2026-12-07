# SatRAR Benchmark Summary (stage4-speedup)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage4-reduce-redundant-work` @ `66f7ff3b1e075fa6e456f55c8d2de0ab1ebb13f4` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[1, 2, 3]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| standard_off | 1 | 60 | 57.392 | CertifiedImprovement | 30777 -> 30580 | 197 | 97 | 0/0/0 | 1/147 | 7630 | 132.95 | 34.8223 | 9.9943 | 26.2105 | 3.4741 | 2.1054 | 12.4398 | ok |
| standard_off | 2 | 60 | 57.363 | CertifiedImprovement | 30777 -> 30595 | 182 | 88 | 0/0/0 | 1/132 | 6843 | 119.29 | 36.8667 | 9.8673 | 26.1661 | 3.1665 | 1.9243 | 10.8136 | ok |
| standard_off | 3 | 60 | 57.363 | CertifiedImprovement | 30777 -> 30599 | 178 | 82 | 0/0/0 | 1/122 | 6343 | 110.58 | 37.1649 | 9.9450 | 27.8074 | 2.9901 | 1.8387 | 10.1819 | ok |
| w1_off_tiered | 1 | 60 | 57.268 | CertifiedImprovement | 30777 -> 30506 | 271 | 133 | 0/0/0 | 0/68 | 6295 | 109.92 | 28.7613 | 8.3103 | 12.0699 | 2.6224 | 3.0297 | 18.1289 | ok |
| w1_off_tiered | 2 | 60 | 57.389 | CertifiedImprovement | 30777 -> 30529 | 248 | 124 | 0/0/0 | 1/62 | 5698 | 99.29 | 31.5013 | 8.8752 | 13.0068 | 2.4387 | 2.7585 | 15.5106 | ok |
| w1_off_tiered | 3 | 60 | 57.287 | CertifiedImprovement | 30777 -> 30506 | 271 | 135 | 0/1/1 | 1/69 | 6316 | 110.25 | 29.3327 | 10.5517 | 12.5726 | 2.6988 | 3.0287 | 17.2850 | ok |
| w1_off_shallow | 1 | 60 | 57.289 | CertifiedImprovement | 30777 -> 30498 | 279 | 138 | 0/0/0 | 1/70 | 6409 | 111.87 | 27.9210 | 9.0034 | 11.9134 | 2.7935 | 3.1233 | 18.4590 | ok |
| w1_off_shallow | 2 | 60 | 57.258 | CertifiedImprovement | 30777 -> 30525 | 252 | 123 | 0/0/0 | 0/61 | 5643 | 98.55 | 31.5032 | 8.7027 | 12.6766 | 2.4241 | 2.7374 | 15.2023 | ok |
| w1_off_shallow | 3 | 60 | 57.088 | CertifiedImprovement | 30777 -> 30498 | 279 | 138 | 0/1/1 | 0/70 | 6440 | 112.81 | 28.3645 | 10.7260 | 12.3345 | 2.7235 | 3.0861 | 17.7840 | ok |
| w1_adaptive_zero | 1 | 60 | 57.375 | CertifiedImprovement | 30777 -> 30517 | 260 | 129 | 6/6/4 | 1/66 | 6059 | 105.60 | 30.2004 | 8.4989 | 12.6882 | 2.5739 | 2.9202 | 16.8623 | ok |
| w1_adaptive_zero | 2 | 60 | 57.260 | CertifiedImprovement | 30777 -> 30507 | 270 | 132 | 2/2/2 | 0/66 | 6072 | 106.04 | 30.2404 | 8.6159 | 11.8223 | 2.6364 | 2.9347 | 16.6906 | ok |
| w1_adaptive_zero | 3 | 60 | 57.408 | CertifiedImprovement | 30777 -> 30490 | 287 | 138 | 5/5/3 | 1/70 | 6432 | 112.04 | 28.7950 | 10.1237 | 12.5180 | 2.7633 | 3.1226 | 17.6498 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| standard_off | 60 | 3 | 185.67 | 178 / 197 | 0/0 | 120.94 | 36.28 | 9.94 | 26.73 | 11.15 | 1.96 |
| w1_off_tiered | 60 | 3 | 263.33 | 248 / 271 | 0/1 | 106.49 | 29.87 | 9.25 | 12.55 | 16.97 | 2.94 |
| w1_off_shallow | 60 | 3 | 270.00 | 252 / 279 | 0/1 | 107.74 | 29.26 | 9.48 | 12.31 | 17.15 | 2.98 |
| w1_adaptive_zero | 60 | 3 | 272.33 | 260 / 287 | 13/9 | 107.89 | 29.75 | 9.08 | 12.34 | 17.07 | 2.99 |
