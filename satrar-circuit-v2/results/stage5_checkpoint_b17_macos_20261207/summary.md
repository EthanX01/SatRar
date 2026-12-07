# SatRAR Benchmark Summary (stage5-checkpoint)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/stage5-scale-b18-b19` @ `91edd2d62b14be8c7a7328e336d03e273f0289a7` (tracked dirty: `False`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)` (`build_type=Release`, `generator=Ninja`)
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | UC Berkeley, ABC 1.01 (compiled Aug  5 2026 05:43:12)`)
- **Input**: `satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[3]` (executed sequentially on one host)

> **Timing note**: Phase timers overlap hierarchically and are **not** additive. `search_s` includes `projection_s`, `setup_s`, `shallow_s`, `deep_s`, and hop-2 search; `lookahead_s` includes hop-2 search plus speculative `revision_rebuild_s`; `checkpoint_s = serialize_s + checkpoint_cec_s`; `cec_s = move_cec_s + checkpoint_cec_s`.

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Zero Res/Pos/Com | Lookahead Trunc | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| ckpt_1 | 3 | 60 | 57.274 | CertifiedImprovement | 30777 -> 30488 | 289 | 139 | 5/5/3 | 0/70 | 6489 | 113.30 | 29.0374 | 10.4678 | 12.5627 | 2.7610 | 3.1190 | 17.3417 | ok |
| ckpt_20 | 3 | 60 | 55.195 | CertifiedImprovement | 30777 -> 30451 | 326 | 157 | 6/6/4 | 0/80 | 7360 | 133.35 | 31.9592 | 12.0265 | 13.9856 | 3.1486 | 0.4024 | 14.2400 | ok |
| ckpt_50 | 3 | 60 | 55.358 | CertifiedImprovement | 30777 -> 30446 | 331 | 159 | 6/6/4 | 0/81 | 7452 | 134.61 | 32.2944 | 12.0954 | 14.1660 | 3.1740 | 0.2145 | 14.1857 | ok |
| ckpt_100 | 3 | 60 | 55.401 | CertifiedImprovement | 30777 -> 30448 | 329 | 159 | 6/6/4 | 1/81 | 7423 | 133.99 | 32.4847 | 12.1907 | 14.1397 | 3.2125 | 0.1312 | 14.0334 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Zero Res/Com | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|
| ckpt_1 | 60 | 1 | 289.00 | 289 / 289 | 5/3 | 113.30 | 29.04 | 10.47 | 12.56 | 17.34 | 3.12 |
| ckpt_20 | 60 | 1 | 326.00 | 326 / 326 | 6/4 | 133.35 | 31.96 | 12.03 | 13.99 | 14.24 | 0.40 |
| ckpt_50 | 60 | 1 | 331.00 | 331 / 331 | 6/4 | 134.61 | 32.29 | 12.10 | 14.17 | 14.19 | 0.21 |
| ckpt_100 | 60 | 1 | 329.00 | 329 / 329 | 6/4 | 133.99 | 32.48 | 12.19 | 14.14 | 14.03 | 0.13 |
