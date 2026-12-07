# SatRAR Benchmark Summary (stage6-full)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage6-p0-p1-p2-backtrack` @ `2c2942ecb2f140aa86d958a76d9bfc00eb5c29c3` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[3]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| stage6_p012_bt | 3 | 7200 | 7195.700 | CertifiedImprovement | 30777 -> 20700 | 10077 | 10289 | 15969/4904/2261 | 0/26363 | 2490198 | 346.07 | 5913.4100 | 2850.1600 | 1937.1400 | 331.5690 | 9.4088 | 728.2160 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| stage6_p012_bt | 7200 | 1 | 10077.00 | 10077 / 10077 | 15969/2261 | 346.07 | 5913.41 | 2850.16 | 1937.14 | 728.22 | 9.41 |
