# SatRAR Benchmark Summary (stage6-full)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage6-p0-p1-p2-backtrack` @ `2c2942ecb2f140aa86d958a76d9bfc00eb5c29c3` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b18.bench` (SHA-256: `ba232b64dd146a7ab37f127dbc32bcefb192c342e4420af9b131051f27c609ce`, native gates: `111241`, DFF: `3320`)
- **Seeds**: `[1]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| stage6_p012_bt | 1 | 7200 | 7195.938 | CertifiedImprovement | 111241 -> 87078 | 24163 | 18700 | 9340/9098/3649 | 1/12238 | 759067 | 105.49 | 2612.3200 | 1239.4000 | 1936.9000 | 929.3100 | 67.1533 | 2611.4500 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| stage6_p012_bt | 7200 | 1 | 24163.00 | 24163 / 24163 | 9340/3649 | 105.49 | 2612.32 | 1239.40 | 1936.90 | 2611.45 | 67.15 |
