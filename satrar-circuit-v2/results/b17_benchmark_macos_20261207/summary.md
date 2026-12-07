# SatRAR Benchmark Summary (full)

## Environment & Provenance
- **Host**: `macOS-26.4-arm64-arm-64bit-Mach-O` (`arm64`, `EthandeMac-mini-295.local`, CPUs: `10`)
- **Git**: `work/b17-benchmark-runner` @ `6944304b98b96a5cb1b84b9b3bb184b213d0f8f2` (tracked dirty: `True`)
- **Toolchain**: `Apple clang version 21.0.0 (clang-2100.0.123.102)`
- **ABC**: `/opt/homebrew/Cellar/yosys/0.68/bin/yosys-abc` (`Yosys 0.68+post (git sha1 c12172fbae8af5e20f6fb52e3d4e92d56ed587b6, Release, AppleClang clang++ 21.0.0.21000101) | ======== ABC command line "quit"`)
- **Input**: `/Users/ethan/Desktop/EdaLab/satrar-cpp/benchmarks/inputs/itc99/b17.bench` (SHA-256: `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`, native gates: `30777`, DFF: `1415`)
- **Seeds**: `[1, 2, 3]` (executed sequentially on one host)

## Per-Run Results

| Run | Seed | Limit(s) | Wall(s) | Status | Gates | Saved | Moves | Queries | Queries/s | Search(s) | Projection(s) | Lookahead(s) | Rebuild(s) | Serialize(s) | CEC(s) | Disk Verify |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| smoke_off | 1 | 30 | 27.382 | CertifiedImprovement | 30777 -> 30734 | 43 | 22 | 1631 | 59.57 | 21.8665 | 5.1284 | 14.2220 | 1.1029 | 0.5277 | 2.7488 | ok |
| smoke_off | 2 | 30 | 27.259 | CertifiedImprovement | 30777 -> 30734 | 43 | 21 | 1579 | 57.93 | 21.9729 | 4.4764 | 14.2064 | 1.0648 | 0.5276 | 2.6270 | ok |
| smoke_off | 3 | 30 | 27.248 | CertifiedImprovement | 30777 -> 30742 | 35 | 15 | 1126 | 41.32 | 22.8866 | 5.2925 | 15.6109 | 0.7616 | 0.4133 | 1.9332 | ok |
| smoke_on | 1 | 30 | 27.349 | CertifiedImprovement | 30777 -> 30740 | 37 | 20 | 1555 | 56.86 | 22.0783 | 5.7921 | 14.4495 | 1.0779 | 0.4822 | 2.5998 | ok |
| smoke_on | 2 | 30 | 27.015 | CertifiedImprovement | 30777 -> 30739 | 38 | 20 | 1570 | 58.12 | 21.5319 | 5.2687 | 13.6664 | 1.1651 | 0.5281 | 2.7687 | ok |
| smoke_on | 3 | 30 | 27.404 | CertifiedImprovement | 30777 -> 30744 | 33 | 16 | 1223 | 44.63 | 22.9402 | 5.5241 | 15.3140 | 0.8936 | 0.4350 | 2.0804 | ok |
| standard_off | 1 | 60 | 57.683 | CertifiedImprovement | 30777 -> 30703 | 74 | 37 | 2947 | 51.09 | 47.2176 | 9.5770 | 31.2123 | 2.1505 | 0.9924 | 5.1763 | ok |
| standard_off | 2 | 60 | 57.401 | CertifiedImprovement | 30777 -> 30697 | 80 | 38 | 2872 | 50.03 | 47.1869 | 9.6189 | 30.2694 | 2.0423 | 0.9223 | 4.8967 | ok |
| standard_off | 3 | 60 | 57.253 | CertifiedImprovement | 30777 -> 30710 | 67 | 31 | 2369 | 41.38 | 48.6343 | 10.0223 | 32.2444 | 1.6290 | 0.7615 | 3.8637 | ok |
| standard_on | 1 | 60 | 57.401 | CertifiedImprovement | 30777 -> 30696 | 81 | 42 | 3203 | 55.80 | 46.7369 | 10.8869 | 29.9778 | 2.2280 | 0.9668 | 5.4236 | ok |
| standard_on | 2 | 60 | 57.315 | CertifiedImprovement | 30777 -> 30693 | 84 | 42 | 3276 | 57.16 | 46.4386 | 10.5958 | 29.7294 | 2.2265 | 0.9779 | 5.5259 | ok |
| standard_on | 3 | 60 | 57.403 | CertifiedImprovement | 30777 -> 30708 | 69 | 34 | 2639 | 45.97 | 48.5489 | 10.0657 | 31.7942 | 1.7994 | 0.7897 | 4.2562 | ok |

## Per-Configuration Aggregates

| Config | Limit(s) | Runs | Mean Saved | Min/Max Saved | Mean Queries/s | Mean Search(s) | Mean Projection(s) | Mean Lookahead(s) | Mean CEC(s) | Mean Serialize(s) |
|---|---:|---:|---:|---|---:|---:|---:|---:|---:|---:|
| smoke_off | 30 | 3 | 40.33 | 35 / 43 | 52.94 | 22.24 | 4.97 | 14.68 | 2.44 | 0.49 |
| smoke_on | 30 | 3 | 36.00 | 33 / 38 | 53.20 | 22.18 | 5.53 | 14.48 | 2.48 | 0.48 |
| standard_off | 60 | 3 | 73.67 | 67 / 80 | 47.50 | 47.68 | 9.74 | 31.24 | 4.65 | 0.89 |
| standard_on | 60 | 3 | 78.00 | 69 / 84 | 52.98 | 47.24 | 10.52 | 30.50 | 5.07 | 0.91 |
