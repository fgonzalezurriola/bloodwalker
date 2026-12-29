# bloodwalker Architecture (v2 — Post-Astra Adversarial Review)

`bloodwalker` is an application launcher and command palette for Linux (x86_64/arm64 little-endian), Wayland, and Niri, written from scratch in Blood (`v0.0.19`).

All **3 CRITICAL** (C1–C3) and **12 HIGH** (H1–H12) findings from the Hito 0 adversarial review, along with key MEDIUM/LOW recommendations (M1–M12, L1–L4), are incorporated below.

---

## Verified environment facts

- **Blood toolchain**: `~/.blood/bin/blood` (`v0.0.19`), clang 23.1.7.
- **Compositor**: Niri on `$XDG_RUNTIME_DIR/wayland-1` and `$NIRI_SOCKET` (`/run/user/1000/niri.*.sock`).
  - Live Wayland globals verified: `wl_compositor` v6, `wl_shm` v2, `zwlr_layer_shell_v1` v5, `wp_fractional_scale_manager_v1` v1, `wp_viewporter` v1, `wl_seat` v9, `wl_output` v4, `wp_cursor_shape_manager_v1` v2.
  - Niri IPC over `AF_UNIX`: send `"Windows"\n`, receive `{"Ok":{"Windows":[...]}}\n`; send `{"Action":{"FocusWindow":{"id":N}}}\n`, receive `{"Ok":"Handled"}\n`.
- **T3 Code integration**:
  - SQLite DB (WAL mode, ~2.87 GB main file + ~40 MB `-wal`): `$HOME/.t3/userdata/statev2.sqlite`.
  - Local environment ID file: `$HOME/.t3/userdata/environment-id` (UUID, trimmed).
  - Verified deep-link format (`promptLinkAppPath` + `handleSecondInstance` in `app.asar`):
    `t3code://threads/<environmentId>/<threadId>`
  - Launch handler (`com.t3tools.T3Code.desktop`): `/opt/t3code-nightly-bin/t3code %U`.
  - Niri `app_id`: `com.t3tools.T3Code`.
- **Visual baseline**: Noctalia theme (`~/.config/walker/themes/noctalia/style.css`):
  - `surface`: `#181818`, `surfaceVariant`: `#282828`, `onSurface`: `#e4e4ef`, `onSurfaceVariant`: `#95a99f`, `primary`: `#ffdd33`, `secondary`: `#96a6c8`, `error`: `#f43841`, `outline`: `#646464`.

---

## Workspace layout

Splitting minimal IPC/OS FFI (`blood_ipc_sys`) from desktop/UI/SQLite FFI (`blood_sys`) ensures the thin client binary (`bloodwalker`) links **zero** FreeType, Fontconfig, SQLite, or xkbcommon shared libraries (addresses M4).

```
bloodwalker/
├── workspace.blood
├── ARCHITECTURE.md
├── blood_fff/              # Pure Blood fuzzy search engine, Unicode folding, ranking, frecency
│   ├── package.blood
│   └── src/
│       ├── lib.blood       # Corpus, Item, Query, MatchResult, SearchScratch, two-phase pipeline
│       ├── fold.blood      # UTF-8 scalar decoder, Latin/combining folding, half-open [start,end) byte spans, boundary metadata
│       ├── score.blood     # Subsequence precheck, bounded DP scorer, highlight reconstruction for top-K winners only
│       ├── frecency.blood  # Decaying accumulator (prev * decay(dt) + 1) + same-dir atomic TSV persistence
│       └── fff_tests.blood # Unit, UTF-8/span, prefilter-equivalence property tests, brute-force DP check, 10k bench
├── blood_ipc_sys/          # Minimal libc-only FFI for AF_UNIX, flock, lstat, SO_PEERCRED, poll, posix_spawn
│   ├── package.blood       # Links ONLY libc (no sqlite/freetype/xkb/fontconfig)
│   ├── csrc/
│   │   └── bw_ipc.c        # Non-blocking AF_UNIX connect/listen/accept/send/recv (MSG_NOSIGNAL, SOCK_CLOEXEC), flock, lstat, SO_PEERCRED, poll, posix_spawn + SIGCHLD reap, statx/ino
│   └── src/
│       ├── lib.blood       # `Ipc`: sockets, poll, deadlines, bounded reads, detached launches
│       └── daemon.blood    # `Resident`: lockfile + owned socket `Server`, `Signals`, `Event`/`Bell`, `Watch`, RSS
├── blood_sys/              # Desktop/daemon native boundary (Wayland SCM_RIGHTS/SHM, timerfd/signalfd/inotify, SQLite RO, xkbcommon+compose, FreeType+Fontconfig)
│   ├── package.blood       # Depends on blood_ipc_sys; links sqlite3, xkbcommon, freetype, fontconfig
│   ├── csrc/
│   │   ├── bw_wl_os.c      # recvmsg(MSG_CMSG_CLOEXEC)/sendmsg SCM_RIGHTS, memfd_create(MFD_CLOEXEC), mmap/munmap, timerfd, signalfd, inotify
│   │   ├── bw_sqlite.c     # Strictly read-only SQLite wrapper (SQLITE_OPEN_READONLY, query_only, trusted_schema=OFF, explicit byte-length row copies)
│   │   ├── bw_xkb.c        # xkbcommon + xkb_compose (MAP_PRIVATE bounded keymap load, dead keys, key+8, modifier mask, repeat check)
│   │   └── bw_font.c       # Fontconfig + FreeType2 glyph rasterizer with bounds/pitch validation & copy-out buffer
│   └── src/
│       └── lib.blood       # Safe Blood extern service & explicit ownership/destroy wrappers
├── blood_wayland/          # Pure Blood Wayland wire protocol client + deterministic mock compositor test harness
│   ├── package.blood
│   └── src/
│       ├── wire.blood      # Strict wire validator (8..=65532, 4B align, NUL strings), object registry (client 2..0xfeffffff, server 0xff000000+), full event-signature fd table, non-blocking tx/rx & fd FIFO
│       ├── protocol.blood  # Version-negotiated interfaces: wl_display, wl_registry, wl_callback, wl_compositor, wl_shm, wl_shm_pool, wl_buffer, wl_surface, zwlr_layer_shell_v1, zwlr_layer_surface_v1, wl_seat, wl_keyboard, wl_pointer, wl_output, wp_fractional_scale_manager_v1, wp_fractional_scale_v1, wp_viewporter, wp_viewport, wp_presentation (optional), wp_cursor_shape_manager_v1 (optional)
│       ├── shm.blood       # Explicit-state SHM slots (Free/Rendering/Committed/Retiring), bounded generations/bytes, safe release retirement
│       ├── client.blood    # Async LayerWindow state machine (Hidden/AwaitConfigure/Mapped/Closing), generation-scoped focus & repeat timerfd
│       └── wl_tests.blood  # Deterministic socketpair mock compositor tests (fragmented frames, coalesced fds, MSG_CTRUNC, partial sends, delayed delete_id, stale leave, rapid resize)
├── blood_ui/               # Pure Blood 2D software renderer, glyph atlas, SDF Noctalia UI, headless PNG export
│   ├── package.blood
│   └── src/
│       ├── canvas.blood    # ARGB8888 premultiplied pixel buffer, SDF rounded rects, borders, clipping, damage tracking
│       ├── font.blood      # Bounded glyph cache over blood_sys FreeType2, UTF-8 measurement, ellipsizing, merged highlight spans
│       ├── icons.blood     # Built-in vector/SDF icons + bounded pure-Blood PNG icon decoder (max dimensions/decompressed bytes)
│       ├── png.blood       # Pure Blood PNG encoder and decoder, and area-averaged downscaling
│       ├── preview.blood   # The pane beside the list: `Preview`, its drawing and a bounded `PreviewCache`
│       └── launcher_ui.blood # Noctalia/Raycast/Walker UI renderer (logical coords -> physical pixels, clamped to configure dims)
├── bloodwalker/            # Daemon (bloodwalkerd) + providers + detached executor + CLI/bench/render-png tools
│   ├── package.blood      # Two programs: `bloodwalker.main` (bloodwalker-tool) and `bloodwalker.daemon_main` (bloodwalkerd)
│   └── src/
│       ├── main.blood      # Subcommands: daemon, query, exec, gui, render-png, clip-ingest, bench
│       ├── provider.blood  # Immutable Snapshot, Item, Action, ProviderKind, prefix routing
│       ├── details.blood   # What an entry has to say in the pane beside the list
│       ├── desktop.blood   # Full XDG Desktop Entry spec parser (unescape -> Exec quoting -> single-pass field codes, Hidden tombstones, TryExec, Terminal, Path)
│       ├── t3code.blood    # Worker-owned read-only SQLite WAL loader, PRAGMA data_version + stat invalidation, validated deep-link & cancellable Niri activation
│       ├── niri.blood      # Non-blocking AF_UNIX Niri IPC client (strict NIRI_SOCKET preference, bounded reads, deadline)
│       ├── calc.blood      # Pure Blood recursive-descent math evaluator (Hito 3)
│       ├── currency.blood  # Offline currency converter over rates.tsv and a blood_fff alias index
│       ├── clipboard.blood # Own history (history.tsv + images/), pins, clip-ingest (Hito 3)
│       ├── system.blood    # System & Niri actions with confirmation for destructive actions (Hito 3)
│       ├── exec.blood      # Absolute-path posix_spawn(POSIX_SPAWN_SETSID, signal reset, close-from, /dev/null) + SIGCHLD reaping
│       ├── sources.blood   # Reads the providers, each apart, and builds snapshots
│       ├── daemon.blood    # Non-blocking single-loop bloodwalkerd, its reader and its launcher task
│       └── daemon_main/    # `main` of bloodwalkerd
├── scripts/
│   └── migrate_elephant.go # Imports Elephant's clipboard and application history (read-only on its side)
└── bloodwalker_cli/        # Ultra-thin client binary `bloodwalker` (depends ONLY on blood_ipc_sys)
    ├── package.blood
    └── src/
        └── main.blood      # Connects to $XDG_RUNTIME_DIR/bloodwalker.sock, bounded retry on spawn, avoids ambiguous toggle replay
```

---

## Key architectural contracts & invariants

### 1. FFI ownership & ABI contract (`blood_ipc_sys`, `blood_sys`) — resolves C3, H5, M4, M5
- `std.Unsafe` is strictly confined to `blood_ipc_sys` and `blood_sys`.
- All native handles are opaque `u64` / newtype handles with explicit `destroy`/`close` functions that also clean up on partial initialization failures.
- Native error codes are returned explicitly (status structs or out-params), never assuming negative-return errno conventions for SQLite (`SQLITE_*`) or `posix_spawn` (returns positive errno directly).
- **Resource lifetime table**:
  - Blood `[T]` -> C receives `(ptr, size_t)`; Blood `@ptr [T]` -> single pointer with explicit capacity parameter.
  - `std.ffi.CStr` -> arena-owned, rejects interior NUL, never retained past the C call.
  - SQLite text -> copied into caller-owned buffer using `sqlite3_column_bytes` BEFORE advancing/resetting statement.
  - FreeType glyph bitmap -> validated for pixel mode, pitch, width, height, and copied into Blood-owned `Vec<u8>` BEFORE next glyph load.
  - SHM mapping -> owned handle storing `(ptr, size, memfd)` with checked overflow arithmetic (`w * 4 * h`) and single cleanup path.
  - Keymap FD -> transferred to `bw_xkb_load_keymap` as sole designated consumer, which ALWAYS closes the FD on every code path (including unsupported formats and errors).
- **Descriptor hygiene & detached process launch (H5)**:
  - Every FD created anywhere uses `O_CLOEXEC`, `SOCK_CLOEXEC`, `MFD_CLOEXEC`, `TFD_CLOEXEC`, `SFD_CLOEXEC`, `IN_CLOEXEC`, or `MSG_CMSG_CLOEXEC`.
  - Detached app launching resolves executables against `PATH` in Blood (rejecting relative non-executable garbage, never falling back to `/bin/sh` on `ENOEXEC`), then calls `posix_spawn` with:
    - `POSIX_SPAWN_SETSID` (new session, detached from daemon controlling tty/pgrp),
    - `POSIX_SPAWN_SETSIGMASK` (empty signal mask — unblocks signals blocked for daemon `signalfd`!),
    - `POSIX_SPAWN_SETSIGDEF` (restores default handlers for `SIGPIPE`, `SIGCHLD`, `SIGTERM`, `SIGINT`),
    - `posix_spawn_file_actions_addopen` redirecting stdin/stdout/stderr to `/dev/null`,
    - `posix_spawn_file_actions_addchdir_np` when `.desktop` specifies `Path=`,
    - `posix_spawn_file_actions_addclosefrom_np(3)` (closing all inherited fds `>= 3`, guaranteeing daemon lockfile/Wayland/IPC fds are never leaked to launched apps).
  - Daemon reaps direct children asynchronously on `SIGCHLD` via `while waitpid(-1, &status, WNOHANG) > 0 {}`.

### 2. Fuzzy engine (`blood_fff`) — resolves H11, M8, M9, M10, L2, L3
- **Unicode scalar folding & span tracking (H11)**:
  - Normalization operates on decoded Unicode scalar values (`u32`), NEVER raw bytes.
  - Word-boundary and camelCase flags (`is_word_start`, `is_camel_start`) are computed on the **original** scalar sequence BEFORE lowercasing/folding.
  - Each emitted folded unit `(folded_ch: u32, orig_start: u32, orig_end: u32, flags: u8)` records its original half-open UTF-8 byte span `[orig_start, orig_end)`:
    - Precomposed `á` -> `('a', [0, 2))`
    - Decomposed `a` + combining acute (`U+0301`) -> `('a', [0, 3))` (combining diacritical marks `U+0300..U+036F` attach to preceding base unit's `orig_end` and are stripped)
    - Multi-char expansion `ß` -> `('s', [0, 2))`, `('s', [0, 2))`
    - Non-Latin scalars (e.g. CJK `東京`) -> preserved verbatim with exact `[start, end)` spans.
  - Before UI rendering, matched `[orig_start, orig_end)` spans are sorted and merged (overlapping/adjacent spans combined) and guaranteed to fall on valid UTF-8 char boundaries.
- **Bitmask prefilter (H11)**:
  - 64-bit mask covers folded ASCII `a-z` (bits 0–25), `0-9` (bits 26–35), and selected punctuation (bits 36–47); any scalar outside that set contributes `0` on BOTH item and query sides. Shift amounts are always bounds-checked (`bit < 64`).
  - Item's combined mask is the OR of all searchable fields (title + subtitle + keywords).
  - Property test asserts: for all generated Unicode/ASCII inputs, every match with prefilter disabled is also returned with prefilter enabled.
- **Query & ranking semantics (M9, M10, L2)**:
  - Leading `'` enters **exact contiguous folded phrase mode** (e.g., `'foo bar` matches contiguous folded substring `"foo bar"`). A lone `'` matches all items (empty exact filter); `''foo` searches for literal `'foo`.
  - Otherwise, whitespace splits query into tokens (AND semantics across item fields; empty tokens ignored).
  - **Two-phase pipeline (M8)** for `< 2 ms` on 10,000 items:
    1. Normalize query once into folded scalar tokens + masks.
    2. Per candidate: O(1) bitmask + minimum-length check -> cheap linear subsequence feasibility pass -> bounded score-only DP (no position reconstruction, using reusable zero-alloc `SearchScratch`; DP tracks `(match_score, skip_score)` with consecutive streak state so escalating streak bonuses are exact; verified against brute-force reference on small inputs per L2).
    3. Maintain bounded top-K (`K = 64`, expandable on demand when scrolling past bottom per L3) using a min-heap/insertion buffer.
    4. Reconstruct and merge highlight spans **only** for the top-K winners (or visible rows).
  - **Deterministic ordering tuple**: `(match_class, text_score, bounded_frecency, recency_bucket, stable_id)` where `match_class` orders exact > prefix > substring > fuzzy, and `frecency` is capped so an unrelated frequently-launched app cannot outrank a strong exact/prefix match.
  - **Frecency decay (M10)**: decaying stored accumulator `new_score = clamp(prev_score * exp(-ln(2) * max(0, dt) / half_life), 0, MAX_SCORE) + 1.0`. Keyed ONLY by stable provider ID (`desktop:<id>`, `t3:<thread_id>`, `sys:<id>`) — never storing raw titles, paths, or clipboard content (M7). Persisted via same-directory temp file + `fsync` + `rename` with `0600` mode in `$XDG_DATA_HOME/bloodwalker/frecency.tsv`, rejecting/escaping tabs & newlines. Single writer (daemon, or CLI when running standalone).

### 3. Pure Blood Wayland wire protocol (`blood_wayland`) — resolves C1, C2, H1, H2, H3, H4, M1, M2, M3
- **Option A selected for default launcher on Niri**:
  - Card-sized unanchored `zwlr_layer_surface_v1` (`anchor = 0`, `set_size(940, 500)`, `exclusive_zone = -1` for exact physical-output centering regardless of panels, `layer = OVERLAY (3)`, `keyboard_interactivity = EXCLUSIVE (1)`).
  - Rationale: ~3.6 MiB double-buffered at 1× (~8.1 MiB at 1.5×) vs 15.8–35.6 MiB full-screen; avoids compositing transparent margins; Niri auto-selects focused output and centers unanchored surfaces. (Outside-click dismissal is explicitly NOT promised via `wl_keyboard.leave` under Option A; Option B full-output mode can be added later as an opt-in config flag.)
- **Complete async LayerWindow state machine (C1)**:
  ```text
  Hidden
    -> create wl_surface, zwlr_layer_surface_v1, wp_viewport (if avail), wp_fractional_scale_v1 (if avail)
    -> set_size(940, 500), set_anchor(0), set_exclusive_zone(-1), set_keyboard_interactivity(1)
    -> wl_surface.commit()   // MANDATORY initial BUFFERLESS commit
    -> AwaitConfigure
    -> receive zwlr_layer_surface_v1.configure(serial, w, h)
       (if w==0/h==0 use default 940x500; clamp UI layout to actual logical dims per M3)
    -> ack_configure(serial)
    -> compute physical dims:
         if fractional scale: phys = (logical * scale_120 + 60) / 120, viewport.set_destination(logical_w, logical_h), buffer_scale = 1 (M1)
         else: use wl_surface.preferred_buffer_scale (v6) or entered wl_output.scale (M2), buffer_scale = scale
    -> render into Free SHM slot -> attach(buf, 0, 0) -> damage_buffer (if surface v4+, else damage) -> commit()
    -> Mapped
  ```
  - `close`/`toggle` while in `AwaitConfigure` cancels cleanly.
  - Teardown ALWAYS destroys child extensions (`wp_viewport`, `wp_fractional_scale_v1`) and role (`zwlr_layer_surface_v1`) BEFORE `wl_surface.destroy()`.
  - `zwlr_layer_surface_v1.closed` is terminal for that surface generation. Configure serials are never reused across generations.
- **Strict wire framing & FD FIFO safety (C2, H1)**:
  - Native little-endian Linux target. Validate `8 <= size <= 65532`, `(size & 3) == 0`, string lengths (`len >= 1`, NUL-terminated, padded length within frame), complete payload consumption.
  - Maintain `ObjectTable` mapping `id -> { iface, version, state (Alive | DestroyedPendingDelete), generation }`.
  - Client IDs allocated strictly in `2..0xfeffffff`; server IDs (`0xff000000..0xffffffff`) stored in a separate map (never dense-indexed). IDs are recycled ONLY after `wl_display.delete_id` (rejecting duplicate frees and wraparound).
  - Negotiate `min(advertised_version, implemented_version)` for every global and gate versioned requests (`damage_buffer` requires `wl_surface >= 4`, `preferred_buffer_scale` requires `wl_surface >= 6`).
  - Maintain a **complete event-signature table** (opcode + expected fd count for every negotiated interface version). Unhandled known events are skipped AND their expected FDs are popped & closed. Any unknown opcode/interface, impossible size, malformed cmsg, or `MSG_CTRUNC` triggers fatal connection teardown (closing all queued FDs) and bounded reconnect.
  - `recvmsg` uses `MSG_CMSG_CLOEXEC` with properly aligned `CMSG_SPACE` buffer and bounded byte/fd queues.
  - Non-blocking `sendmsg` queues payload + optional ancillary FDs; FDs are sent on the first positive write only (`EAGAIN`/`EINTR` before any write preserves them; partial writes resume payload bytes without resending FDs).
- **Focus & keyboard lifecycle (H2, H4)**:
  - Track `(surface_generation, focused_surface_id, has_received_enter)`. Ignore keyboard events not targeting current surface. Close on `wl_keyboard.leave` ONLY when `has_received_enter && surface_id == current_surface_id && generation == current_generation`.
  - Bounded focus-acquisition timeout (e.g. 1500 ms) prevents an invisible/blocked exclusive overlay from lingering forever if Niri lockscreen/grab blocks focus.
  - Bind/release `wl_keyboard` and `wl_pointer` dynamically on `wl_seat.capabilities`.
  - Keymap FD loaded via `MAP_PRIVATE` (bounded size/fstat check, always `munmap` & `close`). Translate keycodes as `key + 8`, apply compositor `wl_keyboard.modifiers` via `xkb_state_update_mask`.
  - Initialize `xkb_compose_table` from user locale (`LC_ALL`/`LC_CTYPE`/`LANG`); reset compose state on hide, leave, clear, keymap replacement, and cancellation. Never synthesize presses from `wl_keyboard.enter.keys`.
  - Key repeat uses `timerfd` in nanoseconds (handles `delay == 0`, caps missed-expiration catch-up to 1 step per wake, disarms & drains on release/leave/hide/rate-change/keyboard-removal). Execution/activation keys (`Return`, `F1`–`F4`, `Escape`) NEVER repeat.
- **SHM buffer management (H3)**:
  - Explicit slot states: `Free | Rendering | Committed | Retiring`.
  - Hard caps: max 4 live slots / 32 MiB total mapped bytes. Never overwrite `Committed` or `Retiring` storage until `wl_buffer.release`. If all slots are busy during rapid resize/redraw, coalesce pending state and defer rendering until `release` or frame callback.
  - Frame callbacks (`wl_surface.frame`) are tracked separately from `wl_buffer.release`.
  - On disconnect, unmap/close all slots immediately without waiting for releases.

### 4. `.desktop` parser (`desktop.blood`) — resolves H6
- Implements the Freedesktop Desktop Entry Specification:
  - `$HOME` must be absolute; otherwise the user database (`getpwuid_r`) is asked, and without an absolute answer every per-user path (XDG user directories, T3 Code data, frecency) is off. Relative `XDG_*` values are ignored.
  - Scans `$XDG_DATA_HOME/applications` followed by `$XDG_DATA_DIRS/applications` (plus Flatpak export dirs).
  - Tracks `(st_dev, st_ino)` of the directories being walked, so links cannot loop, and bounds a scan to 20,000 entries / 64 MiB. Each file is opened once (`O_NONBLOCK`), checked with `fstat` and read from that descriptor, up to 1 MiB.
  - Computes canonical desktop-file ID (relative path with `/` replaced by `-`). Higher-priority directory wins; a high-priority `Hidden=true` acts as a tombstone suppressing lower-priority entries with the same ID.
  - Skips `Type != Application`, `NoDisplay=true`, `Hidden=true`, failing `TryExec`, and mismatched `OnlyShowIn`/`NotShowIn` (using `$XDG_CURRENT_DESKTOP`, e.g. `niri`).
  - Parses `Exec=` in strict order: (1) desktop string unescaping (`\s`, `\n`, `\t`, `\r`, `\\`), (2) Exec quoting (`"..."` with `\"`, `` \` ``, `\$`, `\\`), (3) single-pass field-code expansion (`%% -> %`, `%c -> Name`, `%k -> desktop file path`, `%i -> ["--icon", Icon]` when non-empty, drop `%f/%F/%u/%U` when launching without args; reject deprecated/unknown codes or ambiguous multi-arg codes inside quotes). Preserves empty quoted arguments. Never executes through a shell. The program word may hold no field code and no `=`; at most one file/URL code is allowed. Limits, checked before each append: 16 KiB in total, 4 KiB per argument, 128 arguments, 32 field codes.
  - Supports `Path=` working directory and `Terminal=true` (spawning user's configured terminal e.g. `ghostty -e <argv>`).

### 5. SQLite & T3 Code provider (`t3code.blood`) — resolves H7, H8, H9, H10, M6, M7
- **Honest WAL safety contract (H7)**:
  - Short-lived, strictly read-only SQLite transactions that minimize interference with T3 Code's writer/checkpointer.
  - Opens trusted absolute path `$HOME/.t3/userdata/statev2.sqlite` with `SQLITE_OPEN_READONLY` (no URI injection). Verifies `sqlite3_db_readonly(db, "main") == 1`. Sets `PRAGMA query_only = ON; PRAGMA trusted_schema = OFF; PRAGMA busy_timeout = 20;` and disables extension loading (`sqlite3_enable_load_extension(db, 0)`). An authorizer then allows only `SELECT`, column reads, functions and the `data_version`/`table_info` pragmas, and no transaction may be open after a query. Never runs checkpoints, journal-mode changes, or writable fallbacks; never uses `immutable=1` or `nolock=1` on the live DB.
  - Copies rows out immediately and calls `sqlite3_reset` / `sqlite3_finalize` to release the read snapshot before any folding or indexing.
  - On `SQLITE_BUSY`/`LOCKED`/`CANTOPEN`/`IOERR`/`SCHEMA`, keeps the last valid immutable snapshot and retries with bounded backoff.
- **Invalidation (H8)**:
  - Background worker owns one read-only connection (with NO open transaction between refreshes).
  - Tracks `(exists, st_dev, st_ino, mtime_ns, ctime_ns, size)` for both `statev2.sqlite` and `statev2.sqlite-wal` AND checks `PRAGMA data_version` on the same connection. Reopens connection if `st_ino`/`st_dev` of either file changed (compaction/replacement) or on error. The `environment-id` stat and content count as part of the same footprint.
  - Checks identity/version before and after query; if changed mid-refresh, refreshes again (at most three tries); a read whose files or environment were replaced is dropped. Publishes only complete snapshots.
- **Query (H9)**:
  - Probes schema compatibility for `orchestration_v2_projection_threads` + `projection_projects`. Uses SQLite's lazy `CASE WHEN json_valid(...)` guard and excludes deleted projects, deleted/archived threads, and subagents while keeping projectless threads and normal forks:
  ```sql
  SELECT
      t.thread_id,
      COALESCE(NULLIF(TRIM(t.title), ''), 'Untitled thread'),
      COALESCE(p.title, ''),
      COALESCE(p.workspace_root, ''),
      t.updated_at
  FROM orchestration_v2_projection_threads AS t
  LEFT JOIN projection_projects AS p
      ON p.project_id = t.project_id
  WHERE t.deleted_at IS NULL
    AND t.archived_at IS NULL
    AND p.deleted_at IS NULL
    AND t.thread_id IS NOT NULL
    AND t.thread_id <> ''
    AND t.thread_id NOT LIKE 'thread:subagent:%'
    AND t.thread_id NOT LIKE 'thread:delegated-task:%'
    AND COALESCE(
        CASE WHEN json_valid(t.payload_json)
             THEN json_extract(t.payload_json, '$.lineage.relationshipToParent')
        END,
        ''
    ) <> 'subagent'
  ORDER BY t.updated_at DESC, t.thread_id;
  ```
- **Safe T3 activation & Niri focus (H10)**:
  - Reads and validates `environment-id` alongside the DB snapshot; validates `thread_id` (non-empty, bounded length, rejects NUL/control chars/`/`/`\`/`..`), percent-encodes each path component once, passes `t3code://threads/<env>/<thread>` as a single argv element to `/opt/t3code-nightly-bin/t3code` (another absolute executable only through `--t3-bin`; desktop files and `xdg-open` have no say).
  - Before launching: snapshots current Niri windows, hides launcher and releases exclusive keyboard focus (with `wl_display.sync` barrier when mapped).
  - If an existing T3 Code window (`app_id == "com.t3tools.T3Code"`) is present, focuses the previously focused (or sole) T3 window via Niri IPC and verifies response.
  - If cold-starting (no T3 window existed), runs a cancellable, generation-scoped focus task (poll interval 100 ms, hard deadline 4000 ms) that focuses ONLY an unambiguous newly created T3 window, and cancels immediately if the user switches focus elsewhere or invokes another launch.
  - Niri IPC uses exact `$NIRI_SOCKET` env var (CLI subcommand allows optional `--niri-socket` override or explicit opt-in discovery when running outside compositor shell; daemon launched under Niri uses `$NIRI_SOCKET` directly).

### 6. Daemon event loop, locking & IPC (`bloodwalkerd` + `bloodwalker`) — resolves H12, M11, M12, L4
- **Non-blocking main loop + immutable snapshots (H12)**:
  - Main `poll()` thread handles ONLY: Wayland socket (non-blocking rx/tx), IPC listen + bounded client sockets (max 16 concurrent clients, max 4 KiB line, 500 ms idle timeout, `MSG_NOSIGNAL`), key-repeat `timerfd`, `signalfd` (`SIGTERM`/`SIGINT`/`SIGCHLD`), `inotify` fd (for `.desktop` recursive watches with overflow rescan + burst coalescing per M11), and wake `eventfd`/pipe from the background refresh worker.
  - Background worker thread performs SQLite refreshes, `.desktop` rescans, and builds immutable `CorpusSnapshot` objects, publishing them atomically to the main loop.
  - On `toggle`/`open`: main loop **immediately** shows the launcher using the latest valid snapshot (0 ms I/O stall!) and triggers an async refresh if stale (updating visible results seamlessly when ready).
  - Niri window refresh uses non-blocking `AF_UNIX` connect (`SO_ERROR` check) + bounded read + short deadline (e.g. 50 ms).
  - Wayland disconnect (`EPIPE`/`POLLHUP`/protocol error) tears down all Wayland handles/SHM mappings cleanly and reconnects with bounded exponential backoff.
- **Lockfile & socket ownership (H12)**:
  1. Validate `$XDG_RUNTIME_DIR` is absolute and owned by `geteuid()`.
  2. Open `$XDG_RUNTIME_DIR/bloodwalker.lock` with `O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW` mode `0600`.
  3. Acquire exclusive non-blocking `flock(LOCK_EX | LOCK_NB)` BEFORE touching the socket path. Keep lockfile FD open for daemon lifetime; never unlink the lockfile.
  4. Under lock, `lstat` `$XDG_RUNTIME_DIR/bloodwalker.sock`: refuse symlinks, non-sockets, or foreign UIDs; unlink only confirmed stale socket.
  5. Bind socket with `0600` permissions; verify connecting clients via `SO_PEERCRED` (`cred.uid == geteuid()`).
  6. On clean shutdown, unlink socket only if its `(st_dev, st_ino)` matches the socket bound by this daemon.
- **Thin client (`bloodwalker`)**:
  - Depends only on `blood_ipc_sys`. Connects with short deadline; if daemon is absent (`ENOENT`/`ECONNREFUSED`), spawns `bloodwalkerd` and retries `open` (never replaying an ambiguously delivered `toggle` that could close a freshly opened launcher).
- **Latency measurement (M12)**:
  - Bind optional `wp_presentation` (`presentation-time`) when advertised to report both **commit latency** and **actual display presentation latency** alongside dropped/discarded frames, clearly distinguishing keystroke processing time (< 8 ms) from 120 Hz scanout (~8.33 ms/frame).
- **Hito 3 clipboard & system safety (L4)**:
  - bloodwalker keeps the clipboard's history itself, in `$XDG_DATA_HOME/bloodwalker/clipboard/` (0700, files 0600), fed by `wl-paste --watch bloodwalker-tool clip-ingest`. `history.tsv` has one line per clip, newest first: `id`, `text|image`, unix seconds, `0|1` pinned, media type, payload (`\t \n \r \\` escaped, or `images/<id>.png`). `id` is the first 128 bits of the content's SHA-256. At most 500 clips (pinned ones are never dropped for age), 64 KiB of text or 16 MiB of PNG each. Changes hold `flock` on `.lock` and replace the file atomically; `scripts/migrate_elephant.go` follows the same rules.
  - `images/thumbs/` and `images/previews/` hold smaller copies of `images/<id>.png`; the latter fit 720×720 and exist only for images larger than that. `clip-ingest` makes them, and the daemon's reader makes the previews that older images lack, one at a time while nothing is asked of it. Neither is needed: without one, or for a box with more pixels, the original is decoded.
  - **Preview memory**: `PreviewCache` keeps at most 6 fitted pictures and 8 MiB of pixels, from files of at most 16 MiB and 8192×8192. Hiding the window empties it. `trim_memory` then returns the calling thread's free arena top as well, which `malloc_trim` alone leaves out and the Blood runtime's 64 MiB trim threshold would keep.
  - Clips show only with the `:` prefix or in clipboard mode. Their text is never executed, never recorded in frecency and never passed as an argument: `wl-copy` reads it from its input. A clip marked as sensitive by its owner is not kept.
  - Reboot, Shutdown and Suspend take a second `Enter`, and nothing but `Enter`: any other key takes the question back. They are left out of frecency too.
- **Currency converter**:
  - No network in any binary. `scripts/update-rates.sh` (curl and Python's standard library) writes `$XDG_DATA_HOME/bloodwalker/rates.tsv` atomically: `# date=`, `# base=EUR`, then a code and its rate per euro on each line. The reader task loads it (32 KiB and 300 rates at most) when its `stat` changes; an inotify watch on the directory tells when.
  - Rates that the file lacks come from a table built in, and the result then says `offline fallback`.
  - Every code, symbol, name and origin is one item of a small `blood_fff` index. A single currency must be spelt exactly. With two, a missing letter is found by the index and any other single slip by a Damerau-Levenshtein distance of one; any word that means nothing rejects the whole query.
  - Conversions have ids that frecency does not take.
- **Daemon tasks (as built)**:
  - Three tasks: the main loop (window, IPC, signals, watches), a *reader* (the only one to open the providers' files, coalescing what piled up; it publishes apps, windows and clips before the slower T3 threads) and a *launcher* (starts what was chosen once the window is gone; waiting for T3 Code's window ends when something else is asked for).
  - Nothing is polled but T3's database: once a minute and at each opening. Watches cover the application directories and the clipboard's.
  - After each refresh with the window hidden, the next first frame is drawn ahead, so that its glyphs and icons are cached.
  - Commands: `toggle [mode]`, `open [mode]`, `close`, `reload`, `reload-clip`, `ping`, `stats` (one line of JSON), `quit`; modes `all apps t3 windows calc clipboard`. Answers start with `ok` or `err`, but for `pong` and the JSON.

---

## Verification gates per milestone

- **Hito 1**: `blood check`, `blood test`, `blood lint`; adversarial tests for FFI ownership, malformed `.desktop` entries, Exec argv preservation & tombstones, failed launches, zombie & inherited-FD checks, isolated SQLite WAL contention/replacement/malformed-JSON/fork/subagent fixtures (never mutating live T3 DB!), Unicode span & prefilter-equivalence property tests, brute-force DP check, 10k item release benchmark (p50/p95/p99 < 2 ms, zero inner-loop allocs).
- **Hito 2**: `blood check`, `blood test`, deterministic socketpair mock compositor tests (fragmented frames, coalesced events & FDs, `MSG_CTRUNC`, partial sends, delayed `delete_id`, stale `leave`, seat removal, compose resets, rapid resize & show/hide), headless PNG renders inspected visually at 1× and 1.5× scale + pixel-hash determinism.
- **Hito 3**: Concurrent daemon startup race tests, slow/oversized IPC client tests, disconnect during write, compositor reconnect, Niri timeout handling, cold/warm T3 activation & focus cancellation, thin-client `ldd` check (no GUI/SQLite libs), Gemini 4 Neon before/after benchmarks (warm open commit & presentation < 25 ms, keystroke processing < 8 ms, idle RSS), live E2E test on Niri opening & focusing a real T3 Code thread.
