# SatRAR Benchmark Summary (stage5-negative)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage5-scale-b18-b19` @ `ea3c3ca2a19d8bd1cf963abdd3ec537e29c2a2fc` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-circuit-v2/results/stage5_negative_b17_23014_macos_20261207/neg_m1_s1.bench` (SHA-256: `96256c2ab210c50042b001ccd1019b2686e4bb2bb354aadebf65634499c05ebc`, native gates: `22948`, DFF: `1415`)
- **Seeds**: `[2]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| neg_m1 | 2 | 1200 | 1195.236 | CertifiedImprovement | 22948 -> 22831 | 117 | 180 | 5645/43/38 | 0/11209 | 690625 | 577.81 | 1043.1900 | 593.5920 | 661.3140 | 114.6490 | 0.5850 | 12.1984 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| neg_m1 | 1200 | 1 | 117.00 | 117 / 117 | 5645/38 | 577.81 | 1043.19 | 593.59 | 661.31 | 12.20 | 0.58 |
