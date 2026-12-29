# bloodwalker

A Wayland application launcher, clipboard manager, and command palette for Linux and [Niri](https://github.com/YaLTeR/niri), written from scratch in [Blood](https://blood-lang.org) (`v0.0.19`).

It replaces a GTK4/Go Walker + Elephant setup (`126.6 MiB` for the 4 matching providers; `246.1 MiB` across the full 11-package Arch install) with three compiled binaries (`3.36 MiB` total), a pure-Blood Wayland wire protocol client, a SIMD fuzzy matcher, a 2D SDF software renderer, and native read-only integration with [T3 Code](https://t3.codes).

![Walker + Elephant vs bloodwalker](docs/assets/walker-vs-bloodwalker.png)

## Screenshots

| Unified launcher (1×) | HiDPI search & highlighting (1.5×) |
|---|---|
| ![Default launcher](docs/assets/launcher-default.png) | ![HiDPI search](docs/assets/launcher-search-hidpi.png) |

| Currency converter |
|---|
| ![Currency converter](docs/assets/launcher-currency.png) |

| Clipboard image (`Mod+V`) | Clipboard text (`Mod+V`) |
|---|---|
| ![Clipboard image preview](docs/assets/launcher-clipboard.png) | ![Clipboard text preview](docs/assets/launcher-clipboard-text.png) |

| Inline calculator (`=`) | Destructive confirmation (`>`) |
|---|---|
| ![Calculator](docs/assets/launcher-calc.png) | ![System confirm](docs/assets/launcher-confirm.png) |

## What is inside

The workspace splits into seven packages with `0` uses of `std.Unsafe`:

| Package | Role | Native dependencies |
|---|---|---|
| `blood_fff` | Fuzzy matcher, Unicode/diacritic folding (`á -> a`, `ß -> ss`, combining marks), SIMD pre-scan, decaying frecency | None (pure Blood) |
| `blood_wayland` | Wayland wire protocol client over `AF_UNIX` (`zwlr_layer_shell_v1`, `wp_fractional_scale_v1`, `wp_viewporter`, `wp_cursor_shape_manager_v1`, `wp_presentation`), double-buffered SHM | None directly (uses `blood_sys`) |
| `blood_ui` | ARGB8888 2D SDF canvas, bounded FreeType glyph atlas, bounded pure-Blood PNG encoder/decoder, Noctalia-inspired UI | None directly (uses `blood_sys`) |
| `blood_ipc_sys` | Minimal `AF_UNIX`, `flock`, `SO_PEERCRED`, `poll`, `signalfd`, `eventfd`, `inotify`, and `posix_spawn` shims | `libc` only |
| `blood_sys` | Thin C boundary for Wayland `SCM_RIGHTS`/`memfd`/`mmap`, `xkbcommon` + compose dead keys, FreeType/Fontconfig, and read-only SQLite | `sqlite3`, `xkbcommon`, `freetype2`, `fontconfig` |
| `bloodwalker` | Hot daemon (`bloodwalkerd`), providers (`.desktop`, T3 Code, Niri windows, calculator, clipboard, system), CLI & headless `render-png` tool (`bloodwalker-tool`) | Uses workspace packages |
| `bloodwalker_cli` | Thin toggle client (`bloodwalker`, `363 KB`) | `libc.so.6` only (`blood_ipc_sys`) |

See [ARCHITECTURE.md](ARCHITECTURE.md) for protocol state machines, FFI lifetime rules, and security invariants.

## Features

- **Applications (`.desktop`)**: XDG precedence, `Hidden=true` tombstones, `TryExec`, `OnlyShowIn`/`NotShowIn`, strict 3-stage `Exec=` parser without shell execution, `Terminal=true`, `Path=`, detached `posix_spawn` with `POSIX_SPAWN_SETSID` and `closefrom(3)`.
- **T3 Code threads**: reads `$HOME/.t3/userdata/statev2.sqlite` strictly read-only (`SQLITE_OPEN_READONLY`, `PRAGMA query_only = ON`, `sqlite3_set_authorizer` blocking transactions/writes/config changes), tracks `PRAGMA data_version` plus DB and `-wal` identities, opens `t3code://threads/<environmentId>/<threadId>`, and focuses the T3 Code window in Niri.
- **Niri windows**: direct non-blocking `AF_UNIX` JSON IPC over `$NIRI_SOCKET`.
- **Clipboard history (`Mod+V` / `:` prefix)**: persistent text + PNG thumbnails in `$XDG_DATA_HOME/bloodwalker/clipboard/`, pinning (`Ctrl+P`), deletion (`Ctrl+D`), and `wl-paste --watch` ingestion. Never executes clipboard text or records it in app frecency.
- **Preview pane (`Tab` shows or hides it)**: the selected result in full beside the list: copied images with their dimensions, wrapped text or code, the project and last change of a T3 thread, the details of an app or window, a large answer for sums and currencies, and a warning before Suspend, Reboot, or Shutdown. Windows narrower than 720 px show only the list. The daemon keeps 720 px copies of larger clipboard images in `clipboard/images/previews/` and lets decoded pictures go when the window closes.
- **Inline calculator (`=` prefix or any math expression)**: pure-Blood recursive-descent parser (`+ - * / ^ % ()`, `sqrt`, `sin`, `cos`, `tan`, `ln`, `log`, `abs`, `floor`, `ceil`, `round`, `pi`, `e`); `Enter` copies the result via `wl-copy -n`.
- **Currency converter**: `500czk eur`, `$50 to clp`, `1.5k coronas a euros`, or just `500czk` for the two usual currencies. 35 currencies by code, symbol, or name in English, Spanish, and Czech, with typo tolerance from `blood_fff` when two currencies are named. `Enter` copies the plain number. The daemon never goes online: it reads `$XDG_DATA_HOME/bloodwalker/rates.tsv`, which [scripts/update-rates.sh](scripts/update-rates.sh) refreshes, and says so when it falls back to the built-in rates or when the file is more than 7 days old.
- **System actions (`>` prefix)**: Lock Screen (`noctalia` if installed, else `loginctl lock-session`), Niri Overview, Reload, plus double-`Enter` confirmation for Suspend, Reboot, and Shutdown.
- **Keyboard & Wayland**: full UTF-8 and dead-key accents via `xkbcommon` + compose (`á`, `ñ`, Czech diacritics), `timerfd` key repeat, fractional HiDPI scaling, `F1`–`F4` quick activation, `Ctrl+N`/`P`, `PageUp`/`PageDown`, pointer hover/click/scroll, and headless `render-png` for automated visual checks.

## Benchmarks

Head-to-head on AMD Ryzen 5 4600H (Linux `7.4.0-6-cachyos`), isolated `niri 26.04` (`Xvfb 1920×1080`), measured externally through a transparent Wayland wire proxy (`30` warm cycles, `38` wire-injected keystrokes, `5` cold starts) and `/proc/<pid>/smaps_rollup`. Elephant `2.22.1` loads only the **4 matching providers** (`desktopapplications`, `clipboard`, `calc`, `windows`) against clean D-Bus (`NO_AT_BRIDGE=1`, `GTK_A11Y=none`, `GSK_RENDERER=cairo`). Full methodology and raw data are in [docs/BENCHMARKS.md](docs/BENCHMARKS.md) and [docs/bench-results.json](docs/bench-results.json).

| Metric | Walker 2.17.2 + Elephant 2.22.1 (4 providers) | bloodwalker (4-provider parity) | bloodwalker (+992 T3 threads) | Ratio (parity) |
|---|---:|---:|---:|---:|
| Warm open → Wayland commit (p50 / p95) | 78.80 ms / 95.23 ms | **7.20 ms** / 8.08 ms | **7.47 ms** / 8.93 ms | **10.9× faster** |
| Keystroke → Wayland commit (p50 / p95) | 26.00 ms / 38.60 ms | **1.12 ms** / 1.30 ms | **1.01 ms** / 1.41 ms | **23.2× faster** |
| Toggle CLI wall time (p50 / p95) | 52.24 ms / 68.82 ms | **1.75 ms** / 2.11 ms | **1.88 ms** / 2.11 ms | **29.8× faster** |
| Cold start → first commit (p50) | 280.81 ms | **60.47 ms** | **52.18 ms** | **4.6× faster** |
| Idle RSS after use | 158.3 MiB | **12.3 MiB** | **17.8 MiB** | **12.9× less** |
| Idle PSS after use | 125.9 MiB | **4.6 MiB** | **9.2 MiB** | **27.6× less** |
| Idle Private_Dirty after use | 108.2 MiB | **2.7 MiB** | **7.1 MiB** | **40.2× less** |
| Idle threads / open FDs | 35 / 26 | **4 / 10** | **4 / 13** | **8.8× fewer threads** |
| Disk size (4 matching providers) | 126.6 MiB | **3.36 MiB** | **3.36 MiB** | **37.7× smaller** |
| Client shared libraries (`ldd`) | 144 | **3** (`libc.so.6` only) | **3** (`libc.so.6` only) | **48× fewer** |

Standalone `blood_fff` search on 10,000 synthetic items (`bloodwalker-tool bench --items 10000 --iters 200`): `0.17 ms` p50 / `0.45 ms` p99, `0` warm allocations, `4.54 ms` index build. On a live GPU-accelerated Niri desktop, `bloodwalker` measures `4.05 ms` warm open-to-commit.

## Requirements

- [Blood](https://blood-lang.org) `0.0.19` and `clang`
- System libraries: `sqlite3`, `xkbcommon`, `freetype2`, `fontconfig`
- Runtime tools for clipboard mode: `wl-clipboard` (`wl-copy`, `wl-paste`)
- A Wayland compositor supporting `zwlr_layer_shell_v1` (built and tested for [Niri](https://github.com/YaLTeR/niri))

## Build and install

```bash
blood check
blood test --release

blood build bloodwalker.daemon_main --release -o bin/bloodwalkerd
blood build bloodwalker_cli.main --release -o bin/bloodwalker
blood build bloodwalker.main --release -o bin/bloodwalker-tool

install -Dm755 bin/bloodwalker ~/.local/bin/bloodwalker
install -Dm755 bin/bloodwalkerd ~/.local/bin/bloodwalkerd
install -Dm755 bin/bloodwalker-tool ~/.local/bin/bloodwalker-tool
```

Verify the thin client only links `libc`:

```bash
ldd ~/.local/bin/bloodwalker
```

### Systemd user services

Copy the unit files from [examples/](examples/) and start them:

```bash
install -Dm644 examples/bloodwalkerd.service ~/.config/systemd/user/bloodwalkerd.service
install -Dm644 examples/bloodwalker-clip-text.service ~/.config/systemd/user/bloodwalker-clip-text.service
install -Dm644 examples/bloodwalker-clip-image.service ~/.config/systemd/user/bloodwalker-clip-image.service

systemctl --user daemon-reload
systemctl --user enable --now bloodwalkerd.service bloodwalker-clip-text.service bloodwalker-clip-image.service
```

### Daily exchange rates (optional)

`bloodwalker-update-rates` needs `curl` and `python3`, and is the only part that uses the network:

```bash
install -Dm755 scripts/update-rates.sh ~/.local/bin/bloodwalker-update-rates
install -Dm644 examples/bloodwalker-rates.service ~/.config/systemd/user/bloodwalker-rates.service
install -Dm644 examples/bloodwalker-rates.timer ~/.config/systemd/user/bloodwalker-rates.timer

systemctl --user daemon-reload
systemctl --user enable --now bloodwalker-rates.timer
bloodwalker-update-rates
```

### Niri keybinds

Add to your Niri `binds { ... }` block (see [examples/niri-keybinds.kdl](examples/niri-keybinds.kdl)):

```kdl
Mod+A hotkey-overlay-title="App Launcher: Bloodwalker" { spawn "bloodwalker" "toggle"; }
Mod+V hotkey-overlay-title="Clipboard: Bloodwalker" { spawn "bloodwalker" "toggle" "-m" "clipboard"; }
```

### Migrating from Walker / Elephant

If you already have Elephant clipboard and app-frequency data in `~/.cache/elephant/`, preview and migrate it with Go (stdlib only):

```bash
go run scripts/migrate_elephant.go --dry-run
go run scripts/migrate_elephant.go
bloodwalker reload
```

## Usage

- **Prefixes**: `t:` or `@t` (T3 Code threads), `$` (Niri windows), `:` (clipboard), `=` (calculator and currencies), `>` (system actions), `'` (exact folded substring).
- **Keys**: `Up`/`Down`, `Ctrl+N`/`Ctrl+P`, `PageUp`/`PageDown`, `F1`–`F4` (quick open), `Enter` (activate/copy), `Tab` (show or hide the preview), `Ctrl+P` (pin in clipboard mode), `Ctrl+D` (delete in clipboard mode), `Esc` (close).
- **T3 Code binary override**: pass `--t3-bin /path/to/t3code` to `bloodwalkerd` or `bloodwalker-tool` if T3 Code is not at `/opt/t3code-nightly-bin/t3code`.
- **Headless PNG render & benchmark**:
  ```bash
  bloodwalker-tool render-png out.png --fixture --scale 1.5 --query "blood"
  bloodwalker-tool bench --items 10000 --iters 200
  ```

## License

[MIT](LICENSE)
