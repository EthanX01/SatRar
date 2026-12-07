# SatRAR Benchmark Summary (stage3-w1-ablation)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage3-lookahead-budget` @ `f8d7c31cf258df3f3009a592b192ab5bc0698c66` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[1, 2, 3]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| greedy_tiered | 1 | 60 | 57.057 | CertifiedImprovement | 30777 -> 30673 | 104 | 48 | 0/0/0 | 0/0 | 2880 | 50.48 | 43.7883 | 9.2760 | 0.0000 | 0.7582 | 2.1130 | 8.1121 | ok |
| greedy_tiered | 2 | 60 | 57.302 | CertifiedImprovement | 30777 -> 30675 | 102 | 48 | 0/0/0 | 0/0 | 2863 | 49.96 | 43.1861 | 9.9308 | 0.0000 | 0.7629 | 2.1774 | 9.0819 | ok |
| greedy_tiered | 3 | 60 | 57.266 | CertifiedImprovement | 30777 -> 30667 | 110 | 47 | 0/0/0 | 0/0 | 2776 | 48.48 | 44.6497 | 9.8752 | 0.0000 | 0.7506 | 2.0958 | 7.5316 | ok |
| w1_off_tiered | 1 | 60 | 57.313 | CertifiedImprovement | 30777 -> 30654 | 123 | 62 | 0/0/0 | 0/32 | 2965 | 51.73 | 42.9397 | 9.0857 | 16.2611 | 1.8401 | 1.5055 | 8.5600 | ok |
| w1_off_tiered | 2 | 60 | 57.253 | CertifiedImprovement | 30777 -> 30667 | 110 | 55 | 0/0/0 | 0/27 | 2500 | 43.67 | 45.1739 | 9.7271 | 16.3152 | 1.5848 | 1.2687 | 6.7759 | ok |
| w1_off_tiered | 3 | 60 | 57.082 | CertifiedImprovement | 30777 -> 30663 | 114 | 56 | 0/0/0 | 0/28 | 2576 | 45.13 | 44.6204 | 9.5696 | 17.0198 | 1.6457 | 1.3298 | 7.1732 | ok |
| w1_off_shallow | 1 | 60 | 57.388 | CertifiedImprovement | 30777 -> 30655 | 122 | 62 | 0/0/0 | 1/31 | 2844 | 49.56 | 43.4038 | 10.0148 | 16.0896 | 1.8995 | 1.4179 | 8.0869 | ok |
| w1_off_shallow | 2 | 60 | 57.386 | CertifiedImprovement | 30777 -> 30667 | 110 | 56 | 0/0/0 | 1/28 | 2550 | 44.44 | 44.8596 | 9.5995 | 16.2807 | 1.6252 | 1.3013 | 6.8731 | ok |
| w1_off_shallow | 3 | 60 | 57.250 | CertifiedImprovement | 30777 -> 30657 | 120 | 59 | 0/0/0 | 0/29 | 2682 | 46.85 | 44.1346 | 9.8780 | 16.7035 | 1.7349 | 1.3854 | 7.4967 | ok |
| w1_adaptive_zero | 1 | 60 | 57.254 | CertifiedImprovement | 30777 -> 30655 | 122 | 61 | 2/2/2 | 0/30 | 2780 | 48.56 | 43.5014 | 9.4892 | 16.2706 | 1.8060 | 1.4251 | 7.9052 | ok |
| w1_adaptive_zero | 2 | 60 | 57.327 | CertifiedImprovement | 30777 -> 30653 | 124 | 60 | 2/2/2 | 0/30 | 2760 | 48.14 | 44.3623 | 9.6721 | 15.9093 | 1.7918 | 1.3834 | 7.5975 | ok |
| w1_adaptive_zero | 3 | 60 | 57.263 | CertifiedImprovement | 30777 -> 30661 | 116 | 57 | 0/0/0 | 0/28 | 2606 | 45.51 | 44.7239 | 9.5927 | 16.7922 | 1.6608 | 1.3265 | 7.2076 | ok |
| w1_fixed_zero | 1 | 60 | 57.015 | CertifiedImprovement | 30777 -> 30665 | 112 | 62 | 46/45/16 | 0/46 | 4256 | 74.65 | 41.3873 | 13.9170 | 15.0545 | 2.1452 | 2.0994 | 9.1970 | ok |
| w1_fixed_zero | 2 | 60 | 57.272 | CertifiedImprovement | 30777 -> 30687 | 90 | 46 | 35/35/10 | 0/35 | 3260 | 56.92 | 45.0464 | 11.2668 | 13.4424 | 1.5949 | 1.6363 | 7.0675 | ok |
| w1_fixed_zero | 3 | 60 | 57.262 | CertifiedImprovement | 30777 -> 30697 | 80 | 39 | 30/30/8 | 0/30 | 2783 | 48.60 | 46.6942 | 10.5015 | 15.1891 | 1.3455 | 1.4376 | 5.7472 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| greedy_tiered | 60 | 3 | 105.33 | 102 / 110 | 0/0 | 49.64 | 43.87 | 9.69 | 0.00 | 8.24 | 2.13 |
| w1_off_tiered | 60 | 3 | 115.67 | 110 / 123 | 0/0 | 46.84 | 44.24 | 9.46 | 16.53 | 7.50 | 1.37 |
| w1_off_shallow | 60 | 3 | 117.33 | 110 / 122 | 0/0 | 46.95 | 44.13 | 9.83 | 16.36 | 7.49 | 1.37 |
| w1_adaptive_zero | 60 | 3 | 120.67 | 116 / 124 | 4/4 | 47.40 | 44.20 | 9.58 | 16.32 | 7.57 | 1.38 |
| w1_fixed_zero | 60 | 3 | 94.00 | 80 / 112 | 111/34 | 60.06 | 44.38 | 11.90 | 14.56 | 7.34 | 1.72 |
