# SatRAR Benchmark Summary (stage5-negative)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage5-scale-b18-b19` @ `ea3c3ca2a19d8bd1cf963abdd3ec537e29c2a2fc` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-circuit-v2/results/stage5_opt2_b17_1h_multipass_macos_20261207/w1_adaptive_zero_s3.bench` (SHA-256: `4d3ca55d8df5902a2e92789d8515e2b653f6b5d850b2c956b3650dfad18cf38a`, native gates: `23014`, DFF: `1415`)
- **Seeds**: `[1]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| neg_0 | 1 | 180 | 175.185 | CertifiedImprovement | 23014 -> 22977 | 37 | 53 | 1194/22/20 | 1/1194 | 109829 | 626.93 | 156.2570 | 91.0786 | 67.8001 | 12.1971 | 0.1464 | 3.2206 | ok |
| neg_m1 | 1 | 180 | 175.231 | CertifiedImprovement | 23014 -> 22948 | 66 | 103 | 794/16/15 | 0/1558 | 96942 | 553.22 | 148.1970 | 82.9317 | 91.4899 | 16.3169 | 0.1445 | 6.3010 | ok |
| neg_m2 | 1 | 180 | 175.214 | CertifiedImprovement | 23014 -> 22957 | 57 | 91 | 824/16/16 | 0/1625 | 100595 | 574.13 | 147.8670 | 82.9037 | 95.7501 | 16.9806 | 0.1459 | 5.8914 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| neg_0 | 180 | 1 | 37.00 | 37 / 37 | 1194/20 | 626.93 | 156.26 | 91.08 | 67.80 | 3.22 | 0.15 |
| neg_m1 | 180 | 1 | 66.00 | 66 / 66 | 794/15 | 553.22 | 148.20 | 82.93 | 91.49 | 6.30 | 0.14 |
| neg_m2 | 180 | 1 | 57.00 | 57 / 57 | 824/16 | 574.13 | 147.87 | 82.90 | 95.75 | 5.89 | 0.15 |
