# SatRAR Benchmark Summary (stage6-full)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage6-p0-p1-p2-backtrack` @ `06bcc9a921fee08b878baab29c687e8766d98af1` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b18.bench` (SHA-256: `ba232b64dd146a7ab37f127dbc32bcefb192c342e4420af9b131051f27c609ce`, native gates: `111241`, DFF: `3320`)
- **Seeds**: `[1]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| stage6_p012_bt | 1 | 7200 | 7194.407 | CertifiedImprovement | 111241 -> 71648 | 39593 | 33613 | 16048/11801/3130 | 0/32353 | 1560545 | 216.91 | 3083.9500 | 617.1030 | 3312.1400 | 1822.9700 | 110.2580 | 1277.0800 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| stage6_p012_bt | 7200 | 1 | 39593.00 | 39593 / 39593 | 16048/3130 | 216.91 | 3083.95 | 617.10 | 3312.14 | 1277.08 | 110.26 |
