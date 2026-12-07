# SatRAR Benchmark Summary (full)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/b17-benchmark-runner` @ `d7ee8421e0b5eeb6ce5513cc9f9ce137e30ea779` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[1, 2, 3]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Com | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| smoke_off | 1 | 30 | 27.366 | CertifiedImprovement | 30777 -> 30734 | 43 | 22 | 0/0 | 1676 | 61.24 | 22.0275 | 5.0195 | 14.6580 | 1.0795 | 0.4961 | 2.6625 | ok |
| smoke_off | 2 | 30 | 27.247 | CertifiedImprovement | 30777 -> 30734 | 43 | 21 | 0/0 | 1599 | 58.69 | 22.0196 | 4.3794 | 13.9487 | 1.0387 | 0.5249 | 2.6174 | ok |
| smoke_off | 3 | 30 | 27.362 | CertifiedImprovement | 30777 -> 30741 | 36 | 16 | 0/0 | 1160 | 42.39 | 23.0284 | 5.2195 | 15.5349 | 0.7838 | 0.3763 | 1.9239 | ok |
| smoke_on | 1 | 30 | 27.273 | CertifiedImprovement | 30777 -> 30737 | 40 | 21 | 10/0 | 1578 | 57.86 | 21.9008 | 5.6319 | 13.9605 | 1.0508 | 0.5365 | 2.6748 | ok |
| smoke_on | 2 | 30 | 27.394 | CertifiedImprovement | 30777 -> 30736 | 41 | 22 | 11/0 | 1699 | 62.02 | 21.9166 | 5.2973 | 13.8610 | 1.1629 | 0.5274 | 2.7917 | ok |
| smoke_on | 3 | 30 | 27.258 | CertifiedImprovement | 30777 -> 30742 | 35 | 17 | 8/0 | 1273 | 46.70 | 22.8007 | 5.3339 | 14.9429 | 0.8376 | 0.4323 | 2.1503 | ok |
| standard_off | 1 | 60 | 57.254 | CertifiedImprovement | 30777 -> 30697 | 80 | 40 | 0/0 | 3141 | 54.86 | 47.0011 | 9.2419 | 31.0704 | 2.0995 | 0.9543 | 5.0830 | ok |
| standard_off | 2 | 60 | 57.392 | CertifiedImprovement | 30777 -> 30693 | 84 | 40 | 0/0 | 3037 | 52.92 | 47.2857 | 9.5005 | 30.6593 | 2.0560 | 0.9183 | 4.9486 | ok |
| standard_off | 3 | 60 | 57.373 | CertifiedImprovement | 30777 -> 30708 | 69 | 32 | 0/0 | 2444 | 42.60 | 48.7368 | 9.9040 | 32.3663 | 1.6369 | 0.7373 | 3.8673 | ok |
| standard_on | 1 | 60 | 57.343 | CertifiedImprovement | 30777 -> 30696 | 81 | 42 | 21/2 | 3276 | 57.13 | 46.9184 | 10.8583 | 30.3788 | 2.1810 | 0.9734 | 5.2634 | ok |
| standard_on | 2 | 60 | 57.015 | CertifiedImprovement | 30777 -> 30693 | 84 | 42 | 21/0 | 3280 | 57.53 | 46.2975 | 10.4837 | 29.5480 | 2.1931 | 0.9633 | 5.4531 | ok |
| standard_on | 3 | 60 | 57.265 | CertifiedImprovement | 30777 -> 30706 | 71 | 35 | 18/1 | 2712 | 47.36 | 48.2545 | 9.9607 | 31.2992 | 1.8403 | 0.8275 | 4.3554 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| smoke_off | 30 | 3 | 40.67 | 36 / 43 | 0/0 | 54.11 | 22.36 | 4.87 | 14.71 | 2.40 | 0.47 |
| smoke_on | 30 | 3 | 38.67 | 35 / 41 | 29/0 | 55.53 | 22.21 | 5.42 | 14.25 | 2.54 | 0.50 |
| standard_off | 60 | 3 | 77.67 | 69 / 84 | 0/0 | 50.13 | 47.67 | 9.55 | 31.37 | 4.63 | 0.87 |
| standard_on | 60 | 3 | 78.67 | 71 / 84 | 60/3 | 54.01 | 47.16 | 10.43 | 30.41 | 5.02 | 0.92 |
