# SatRAR Benchmark Summary (stage3-width)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage3-lookahead-budget` @ `73c66d71394241e0372b8f84544200287616ca3b` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[1, 2, 3]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| w1_off | 1 | 60 | 57.318 | CertifiedImprovement | 30777 -> 30651 | 126 | 63 | 0/0/0 | 0/33 | 3036 | 52.97 | 43.0776 | 9.0953 | 16.5143 | 1.8475 | 1.4653 | 8.4802 | ok |
| w1_off | 2 | 60 | 57.253 | CertifiedImprovement | 30777 -> 30667 | 110 | 55 | 0/0/0 | 0/27 | 2527 | 44.14 | 45.2687 | 9.7320 | 16.1782 | 1.5904 | 1.2618 | 6.6744 | ok |
| w1_off | 3 | 60 | 57.367 | CertifiedImprovement | 30777 -> 30659 | 118 | 58 | 0/0/0 | 1/29 | 2639 | 46.00 | 44.9396 | 9.6260 | 16.8494 | 1.6968 | 1.2813 | 7.1287 | ok |
| w2_off | 1 | 60 | 57.295 | CertifiedImprovement | 30777 -> 30680 | 97 | 49 | 0/0/0 | 0/50 | 3114 | 54.35 | 45.2522 | 9.3962 | 25.5574 | 1.9887 | 1.1770 | 6.6298 | ok |
| w2_off | 2 | 60 | 57.251 | CertifiedImprovement | 30777 -> 30681 | 96 | 48 | 0/0/0 | 0/48 | 2976 | 51.98 | 45.8320 | 9.7034 | 25.1741 | 1.9537 | 1.0827 | 6.2068 | ok |
| w2_off | 3 | 60 | 57.379 | CertifiedImprovement | 30777 -> 30688 | 89 | 44 | 0/0/0 | 1/43 | 2670 | 46.53 | 46.9988 | 9.9150 | 26.0959 | 1.7733 | 1.0071 | 5.4303 | ok |
| w3_off | 1 | 60 | 57.317 | CertifiedImprovement | 30777 -> 30697 | 80 | 40 | 0/0/0 | 0/60 | 3128 | 54.57 | 47.0136 | 9.2558 | 31.2351 | 2.0957 | 0.9604 | 5.1674 | ok |
| w3_off | 2 | 60 | 57.385 | CertifiedImprovement | 30777 -> 30693 | 84 | 40 | 0/0/0 | 1/58 | 3035 | 52.89 | 47.3752 | 9.4382 | 30.6877 | 2.0526 | 0.9139 | 4.9033 | ok |
| w3_off | 3 | 60 | 57.393 | CertifiedImprovement | 30777 -> 30708 | 69 | 32 | 0/0/0 | 1/46 | 2429 | 42.32 | 48.6804 | 9.9111 | 32.1575 | 1.6264 | 0.7679 | 3.9253 | ok |
| w4_off | 1 | 60 | 57.385 | CertifiedImprovement | 30777 -> 30710 | 67 | 32 | 0/0/0 | 1/63 | 2954 | 51.48 | 48.4378 | 8.9803 | 35.5605 | 2.0219 | 0.7468 | 4.0850 | ok |
| w4_off | 2 | 60 | 57.395 | CertifiedImprovement | 30777 -> 30708 | 69 | 34 | 0/0/0 | 3/65 | 3050 | 53.14 | 48.0668 | 9.2048 | 33.9556 | 2.1235 | 0.8010 | 4.2611 | ok |
| w4_off | 3 | 60 | 57.372 | CertifiedImprovement | 30777 -> 30716 | 61 | 28 | 0/0/0 | 11/54 | 2361 | 41.15 | 49.1166 | 9.8662 | 35.3016 | 1.7395 | 0.6763 | 3.3920 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| w1_off | 60 | 3 | 118.00 | 110 / 126 | 0/0 | 47.70 | 44.43 | 9.48 | 16.51 | 7.43 | 1.34 |
| w2_off | 60 | 3 | 94.00 | 89 / 97 | 0/0 | 50.95 | 46.03 | 9.67 | 25.61 | 6.09 | 1.09 |
| w3_off | 60 | 3 | 77.67 | 69 / 84 | 0/0 | 49.93 | 47.69 | 9.54 | 31.36 | 4.67 | 0.88 |
| w4_off | 60 | 3 | 65.67 | 61 / 69 | 0/0 | 48.59 | 48.54 | 9.35 | 34.94 | 3.91 | 0.74 |
