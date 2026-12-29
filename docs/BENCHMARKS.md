# Benchmarks: Walker + Elephant vs bloodwalker

Measured head-to-head on the same machine, same compositor, and same external Wayland wire observer. Raw measurements are saved in [bench-results.json](bench-results.json) and produced by [scripts/bench_compare.py](../scripts/bench_compare.py).

## Test environment & methodology

- **Hardware**: AMD Ryzen 5 4600H (6C/12T, Zen 2), Linux `7.4.0-6-cachyos`.
- **Compositor**: isolated `niri 26.04` on `Xvfb` (`1920×1080`). Both launchers run CPU software rendering (`GSK_RENDERER=cairo` for GTK4 Walker; Blood 2D SDF software renderer for `bloodwalker`) because `Xvfb` has no DRI3 GPU acceleration.
- **Clean D-Bus**: Walker runs against a dedicated minimal `dbus-daemon` without failing portal/a11y activations (`NO_AT_BRIDGE=1`, `GTK_A11Y=none`) so D-Bus setup noise does not penalize Walker.
- **Fair provider parity**: Elephant `2.22.1` loads only the **4 matching providers** (`desktopapplications`, `clipboard`, `calc`, `windows`), not the full 11-package Arch desktop install (`246.1 MiB`). `bloodwalker` is measured both in **strict parity mode** (apps, clipboard, calc, windows, system) and **full mode** (adding 992 live T3 Code SQLite WAL threads + 178 clipboard entries).
- **External wire timing (zero self-reporting)**: a transparent `AF_UNIX` Wayland proxy forwards bytes and `SCM_RIGHTS` FDs verbatim between Niri and each launcher, recording monotonic timestamps on:
  - **Warm open → first frame commit**: `T0` before spawning the toggle CLI to the first `wl_surface.commit()` with a non-null `wl_buffer` attached (`30` trials after `5` warmup opens).
  - **Keystroke → frame commit**: injecting real `wl_keyboard.key` events directly onto the focused launcher's `wl_keyboard` object and measuring to the next buffered `wl_surface.commit()` (`38` measured keys after `4` warmup keys).
  - **Cold start → first frame commit**: from zero running daemons to the first committed pixel buffer (`5` fresh runs).
- **Memory**: summed externally from `/proc/<pid>/smaps_rollup` (`Rss`, `Pss`, `Private_Dirty`), `/proc/<pid>/status` (`Threads`), and `/proc/<pid>/fd` after 30 open/close cycles plus keystroke typing, settled for 500 ms while hidden.

## Head-to-head results

| Metric | Walker 2.17.2 + Elephant 2.22.1 (4 providers) | bloodwalker (4-provider parity) | bloodwalker (+992 T3 threads) | Ratio (parity) |
|---|---:|---:|---:|---:|
| **Warm open → Wayland commit** (p50 / p95) | 78.80 ms / 95.23 ms | **7.20 ms** / 8.08 ms | **7.47 ms** / 8.93 ms | **10.9× faster** |
| **Keystroke → Wayland commit** (p50 / p95) | 26.00 ms / 38.60 ms | **1.12 ms** / 1.30 ms | **1.01 ms** / 1.41 ms | **23.2× faster** |
| **Toggle CLI wall time** (p50 / p95) | 52.24 ms / 68.82 ms | **1.75 ms** / 2.11 ms | **1.88 ms** / 2.11 ms | **29.8× faster** |
| **Cold start → first commit** (p50) | 280.81 ms | **60.47 ms** | **52.18 ms** | **4.6× faster** |
| **Idle RSS after use** | 158.3 MiB *(74.1 + 84.2)* | **12.3 MiB** | **17.8 MiB** | **12.9× less** |
| **Idle PSS after use** | 125.9 MiB *(43.7 + 82.2)* | **4.6 MiB** | **9.2 MiB** | **27.6× less** |
| **Idle Private_Dirty after use** | 108.2 MiB *(26.0 + 82.2)* | **2.7 MiB** | **7.1 MiB** | **40.2× less** |
| **Threads / open FDs (idle)** | 35 / 26 | **4 / 10** | **4 / 13** | **8.8× fewer threads** |
| **Disk footprint (4 matching providers)** | 126.6 MiB *(132.7 MB)* | **3.36 MiB** *(3.52 MB)* | **3.36 MiB** *(3.52 MB)* | **37.7× smaller** |
| **Client shared libraries (`ldd`)** | 144 | **3** (`libc.so.6` only) | **3** (`libc.so.6` only) | **48× fewer** |

*Note: On a live GPU-accelerated Niri desktop (`AMD Radeon`), `bloodwalker` measures `4.05 ms` warm open-to-commit and `15.8–17.0 MiB` RSS; GTK4 Walker on a hardware GPU may improve rendering time over Cairo, though D-Bus toggle overhead (`52.2 ms` p50), Elephant's `84.2 MiB` RSS / `82.2 MiB` Private_Dirty Go heap, and binary footprint remain structural.*

## Standalone `blood_fff` search benchmark (10,000 items)

Measured with `bloodwalker-tool bench --items 10000 --iters 200` (limit 64, 0 warm heap allocations):

- **Index build (10,000 items)**: `4.54 ms`
- **All queries**: `0.17 ms` p50 / `0.43 ms` p95 / `0.45 ms` p99 / `0.50 ms` max
- **Single-char (10,000 matches)**: `0.04 ms` p50 / `0.07 ms` p99
- **Two-char (9,001 matches)**: `0.31 ms` p50 / `0.36 ms` p99
- **CJK (`"東京"`, 772 matches)**: `0.06 ms` p50 / `0.08 ms` p99
- **Exact phrase**: `0.23 ms` p50 / `0.27 ms` p99
