#!/usr/bin/env python3
"""
Apples-to-apples Wayland wire-level benchmark comparing Walker + Elephant vs bloodwalker.

Measures both launchers on the exact same isolated Niri compositor through an external
transparent Wayland wire timestamping proxy (bytes + SCM_RIGHTS FDs) so neither launcher
self-reports its own latency. Memory is read externally from /proc/<pid>/smaps_rollup.

Outputs JSON results to docs/bench-results.json.
"""

from __future__ import annotations

import array
import json
import os
import pathlib
import platform
import select
import shutil
import signal
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any

ROOT = pathlib.Path(__file__).resolve().parent.parent
BW_CLI = ROOT / "bin" / "bloodwalker"
BW_DAEMON = ROOT / "bin" / "bloodwalkerd"
BW_TOOL = ROOT / "bin" / "bloodwalker-tool"

BENCH_DIR = pathlib.Path("/tmp/bw-bench")
WALKER_BIN = BENCH_DIR / "bin" / "walker"
ELEPHANT_BIN = BENCH_DIR / "bin" / "elephant"
ELEPHANT_PROVIDERS = BENCH_DIR / "elephant" / "providers"


def percentile(vals: list[float], p: float) -> float:
    if not vals:
        return 0.0
    s = sorted(vals)
    k = (len(s) - 1) * p / 100.0
    f = int(k)
    c = min(f + 1, len(s) - 1)
    if f == c:
        return s[f]
    return s[f] + (s[c] - s[f]) * (k - f)


def summarize(vals: list[float]) -> dict[str, Any]:
    if not vals:
        return {"n": 0, "p50": 0.0, "p95": 0.0, "p99": 0.0, "min": 0.0, "max": 0.0, "mean": 0.0}
    return {
        "n": len(vals),
        "p50": round(percentile(vals, 50), 3),
        "p95": round(percentile(vals, 95), 3),
        "p99": round(percentile(vals, 99), 3),
        "min": round(min(vals), 3),
        "max": round(max(vals), 3),
        "mean": round(statistics.mean(vals), 3),
    }


def read_proc_mem(pids: list[int]) -> dict[str, int]:
    totals = {"rss_kib": 0, "pss_kib": 0, "private_dirty_kib": 0, "threads": 0, "fds": 0}
    for pid in pids:
        try:
            with open(f"/proc/{pid}/smaps_rollup", "r", encoding="utf-8") as f:
                for line in f:
                    if line.startswith("Rss:"):
                        totals["rss_kib"] += int(line.split()[1])
                    elif line.startswith("Pss:"):
                        totals["pss_kib"] += int(line.split()[1])
                    elif line.startswith("Private_Dirty:"):
                        totals["private_dirty_kib"] += int(line.split()[1])
            with open(f"/proc/{pid}/status", "r", encoding="utf-8") as f:
                for line in f:
                    if line.startswith("Threads:"):
                        totals["threads"] += int(line.split()[1])
                        break
            totals["fds"] += len(os.listdir(f"/proc/{pid}/fd"))
        except OSError:
            pass
    return totals


def count_ldd(path: pathlib.Path) -> int:
    out = subprocess.check_output(["ldd", str(path)], text=True)
    return len([l for l in out.splitlines() if l.strip()])


def wl_pack(obj_id: int, opcode: int, payload: bytes = b"") -> bytes:
    size = 8 + len(payload)
    return struct.pack("<II", obj_id, (size << 16) | opcode) + payload


class WaylandWireProxy:
    """
    Transparent AF_UNIX proxy between a Wayland client and real Niri compositor.
    Forwards bytes and SCM_RIGHTS FDs verbatim while snooping message headers to record:
      - Exact timestamp of wl_surface.commit() after a non-null wl_surface.attach(buffer)
      - Active wl_keyboard object ID & wl_keyboard.enter so we can inject synthetic
        wl_keyboard.key events directly on the Wayland wire identically for both launchers.
    """

    def __init__(self, listen_path: str, upstream_path: str) -> None:
        self.listen_path = listen_path
        self.upstream_path = upstream_path
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        if os.path.exists(listen_path):
            os.unlink(listen_path)
        self._server.bind(listen_path)
        self._server.listen(16)
        self._server.setblocking(False)

        self.commit_events: list[float] = []  # monotonic ns of commits with buffer attached
        self.any_commit_events: list[float] = []
        self.enter_events: list[tuple[float, int, int]] = []  # (ns, kb_id, surface_id)
        self.leave_events: list[float] = []
        self._commit_cv = threading.Condition(self._lock)

        # Active client socket & keyboard state for injection
        self._active_client: socket.socket | None = None
        self._active_kb_id: int | None = None
        self._inject_serial: int = 900000
        self._threads: list[threading.Thread] = []

        self._accept_thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._accept_thread.start()

    def reset_events(self) -> None:
        with self._lock:
            self.commit_events.clear()
            self.any_commit_events.clear()

    def wait_commit_after(self, t0_ns: int, timeout_s: float = 3.0) -> int | None:
        deadline = time.monotonic() + timeout_s
        with self._commit_cv:
            while True:
                for ts in self.commit_events:
                    if ts >= t0_ns:
                        return ts
                rem = deadline - time.monotonic()
                if rem <= 0:
                    return None
                self._commit_cv.wait(timeout=min(rem, 0.05))

    def wait_enter_after(self, t0_ns: int, timeout_s: float = 3.0) -> bool:
        deadline = time.monotonic() + timeout_s
        with self._commit_cv:
            while True:
                for ts, _kb, _surf in self.enter_events:
                    if ts >= t0_ns:
                        return True
                rem = deadline - time.monotonic()
                if rem <= 0:
                    return False
                self._commit_cv.wait(timeout=min(rem, 0.05))

    def inject_key(self, evdev_keycode: int, pressed: bool) -> int | None:
        """Inject a wl_keyboard.key event directly to the focused launcher client."""
        with self._lock:
            cli = self._active_client
            kb_id = self._active_kb_id
            if cli is None or kb_id is None:
                return None
            self._inject_serial += 1
            serial = self._inject_serial
        now_ms = int(time.monotonic() * 1000) & 0xFFFFFFFF
        state = 1 if pressed else 0
        # wl_keyboard.key opcode = 3: (serial: u32, time: u32, key: u32, state: u32)
        pkt = wl_pack(kb_id, 3, struct.pack("<IIII", serial, now_ms, evdev_keycode, state))
        t_ns = time.perf_counter_ns()
        try:
            cli.sendall(pkt)
            return t_ns
        except OSError:
            return None

    def _accept_loop(self) -> None:
        while not self._stop.is_set():
            r, _, _ = select.select([self._server], [], [], 0.05)
            if not r:
                continue
            try:
                cli, _ = self._server.accept()
            except OSError:
                continue
            up = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                up.connect(self.upstream_path)
            except OSError:
                cli.close()
                up.close()
                continue
            t = threading.Thread(target=self._bridge, args=(cli, up), daemon=True)
            t.start()
            self._threads.append(t)

    def _bridge(self, cli: socket.socket, up: socket.socket) -> None:
        # Per-connection minimal Wayland object tracker
        obj_iface: dict[int, str] = {1: "wl_display"}
        reg_globals: dict[int, str] = {}
        surface_has_buf: dict[int, bool] = {}
        c2s_buf = bytearray()
        s2c_buf = bytearray()

        def forward(src: socket.socket, dst: socket.socket, is_c2s: bool) -> bool:
            try:
                data, ancdata, _flags, _addr = src.recvmsg(65536, socket.CMSG_SPACE(64 * 4))
            except OSError:
                return False
            if not data and not ancdata:
                return False
            now_ns = time.perf_counter_ns()

            # Forward immediately BEFORE snooping to add near-zero latency
            fds: list[int] = []
            out_anc = []
            for cmsg_level, cmsg_type, cmsg_data in ancdata:
                if cmsg_level == socket.SOL_SOCKET and cmsg_type == socket.SCM_RIGHTS:
                    arr = array.array("i")
                    arr.frombytes(cmsg_data[: len(cmsg_data) - (len(cmsg_data) % arr.itemsize)])
                    fds.extend(arr)
                    out_anc.append((cmsg_level, cmsg_type, bytes(arr)))
            try:
                if out_anc:
                    dst.sendmsg([data], out_anc)
                else:
                    dst.sendall(data)
            except OSError:
                for fd in fds:
                    os.close(fd)
                return False
            finally:
                for fd in fds:
                    try:
                        os.close(fd)
                    except OSError:
                        pass

            # Snoop message stream for timing & object tracking
            buf = c2s_buf if is_c2s else s2c_buf
            buf.extend(data)
            off = 0
            blen = len(buf)
            while off + 8 <= blen:
                oid, word = struct.unpack_from("<II", buf, off)
                size = word >> 16
                op = word & 0xFFFF
                if size < 8 or off + size > blen:
                    break
                payload = bytes(buf[off + 8 : off + size])
                off += size
                iface = obj_iface.get(oid, "")

                if is_c2s:
                    if iface == "wl_display" and op == 1 and len(payload) >= 4:
                        new_id = struct.unpack_from("<I", payload, 0)[0]
                        obj_iface[new_id] = "wl_registry"
                    elif iface == "wl_registry" and op == 0 and len(payload) >= 12:
                        # bind(name: u32, iface: str, ver: u32, id: new_id)
                        slen = struct.unpack_from("<I", payload, 4)[0]
                        pad = (slen + 3) & ~3
                        if 8 + pad + 8 <= len(payload):
                            iname = payload[8 : 8 + slen - 1].decode("utf-8", "replace")
                            new_id = struct.unpack_from("<I", payload, 8 + pad + 4)[0]
                            obj_iface[new_id] = iname
                    elif iface == "wl_compositor" and op == 0 and len(payload) >= 4:
                        new_id = struct.unpack_from("<I", payload, 0)[0]
                        obj_iface[new_id] = "wl_surface"
                        surface_has_buf[new_id] = False
                    elif iface == "wl_seat" and op == 1 and len(payload) >= 4:
                        new_id = struct.unpack_from("<I", payload, 0)[0]
                        obj_iface[new_id] = "wl_keyboard"
                    elif iface == "wl_surface" and op == 1 and len(payload) >= 4:
                        # attach(buffer: object, x: i32, y: i32)
                        buf_id = struct.unpack_from("<I", payload, 0)[0]
                        surface_has_buf[oid] = buf_id != 0
                    elif iface == "wl_surface" and op == 6:
                        # commit()
                        has_buf = surface_has_buf.get(oid, False)
                        with self._commit_cv:
                            self.any_commit_events.append(now_ns)
                            if has_buf:
                                self.commit_events.append(now_ns)
                            self._commit_cv.notify_all()
                else:
                    if iface == "wl_display" and op == 1 and len(payload) >= 4:
                        del_id = struct.unpack_from("<I", payload, 0)[0]
                        obj_iface.pop(del_id, None)
                        surface_has_buf.pop(del_id, None)
                    elif iface == "wl_keyboard" and op == 1 and len(payload) >= 8:
                        # enter(serial: u32, surface: object, keys: array)
                        surf_id = struct.unpack_from("<I", payload, 4)[0]
                        with self._commit_cv:
                            self._active_client = cli
                            self._active_kb_id = oid
                            self.enter_events.append((now_ns, oid, surf_id))
                            self._commit_cv.notify_all()
                    elif iface == "wl_keyboard" and op == 2:
                        with self._commit_cv:
                            self.leave_events.append(now_ns)
                            self._commit_cv.notify_all()
            if off:
                del buf[:off]
            return True

        try:
            while not self._stop.is_set():
                r, _, _ = select.select([cli, up], [], [], 0.05)
                if not r:
                    continue
                if cli in r and not forward(cli, up, True):
                    break
                if up in r and not forward(up, cli, False):
                    break
        finally:
            with self._lock:
                if self._active_client is cli:
                    self._active_client = None
                    self._active_kb_id = None
            cli.close()
            up.close()

    def close(self) -> None:
        self._stop.set()
        self._accept_thread.join(timeout=1.0)
        self._server.close()
        if os.path.exists(self.listen_path):
            os.unlink(self.listen_path)


def make_clean_dbus_config(path: pathlib.Path) -> None:
    """Minimal session D-Bus config with NO failing portal service-activation directories."""
    path.write_text(
        """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
""",
        encoding="utf-8",
    )


def start_isolated_niri(run_dir: pathlib.Path) -> tuple[subprocess.Popen, subprocess.Popen, str, str]:
    niri_cfg = run_dir / "niri.kdl"
    niri_cfg.write_text("layout {\n    gaps 0\n}\n", encoding="utf-8")
    xvfb = subprocess.Popen(
        ["Xvfb", ":97", "-screen", "0", "1920x1080x24", "-nolisten", "tcp"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    time.sleep(0.35)
    env = os.environ.copy()
    env["XDG_RUNTIME_DIR"] = str(run_dir)
    env["DISPLAY"] = ":97"
    niri = subprocess.Popen(
        ["niri", "-c", str(niri_cfg)],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    wl_sock = ""
    niri_sock = ""
    for _ in range(50):
        time.sleep(0.08)
        wls = [p for p in run_dir.glob("wayland-*") if not p.name.endswith(".lock")]
        niris = list(run_dir.glob("niri.*.sock"))
        if wls and niris:
            wl_sock = str(wls[0])
            niri_sock = str(niris[0])
            break
    if not wl_sock or not niri_sock:
        raise RuntimeError("Isolated niri failed to start")
    return xvfb, niri, wl_sock, niri_sock


def start_clean_dbus(cfg_path: pathlib.Path) -> tuple[subprocess.Popen, str]:
    proc = subprocess.Popen(
        ["dbus-daemon", f"--config-file={cfg_path}", "--print-address=1", "--nofork"],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    assert proc.stdout is not None
    addr = proc.stdout.readline().strip()
    if not addr:
        raise RuntimeError("Failed to start clean dbus-daemon")
    return proc, addr


def bench_walker(
    base_env: dict[str, str],
    upstream_wl: str,
    run_dir: pathlib.Path,
    gsk_renderer: str,
    warmup: int = 5,
    trials: int = 30,
) -> dict[str, Any]:
    proxy_sock = str(run_dir / f"wl-proxy-walker-{gsk_renderer}")
    proxy = WaylandWireProxy(proxy_sock, upstream_wl)
    env = base_env.copy()
    env["WAYLAND_DISPLAY"] = proxy_sock
    env["NO_AT_BRIDGE"] = "1"
    env["GTK_A11Y"] = "none"
    if gsk_renderer != "default":
        env["GSK_RENDERER"] = gsk_renderer
    else:
        env.pop("GSK_RENDERER", None)

    # 1. Cold start benchmark (5 fresh runs)
    cold_ms: list[float] = []
    for _ in range(5):
        proxy.reset_events()
        t0 = time.perf_counter_ns()
        ep = subprocess.Popen([str(ELEPHANT_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # Wait briefly for elephant socket to listen
        for _w in range(100):
            if (run_dir / "elephant" / "elephant.sock").exists():
                break
            time.sleep(0.005)
        wp = subprocess.Popen([str(WALKER_BIN), "--gapplication-service"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        # Wait until service owns bus name by polling walker toggle
        committed = None
        for _attempt in range(40):
            time.sleep(0.05)
            r = subprocess.run([str(WALKER_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if r.returncode == 0:
                committed = proxy.wait_commit_after(t0, timeout_s=2.0)
                if committed is not None:
                    break
        if committed is not None:
            cold_ms.append((committed - t0) / 1e6)
        wp.terminate()
        ep.terminate()
        try:
            wp.wait(timeout=2)
            ep.wait(timeout=2)
        except subprocess.TimeoutExpired:
            wp.kill()
            ep.kill()
        time.sleep(0.15)

    # 2. Persistent service run for idle memory, warm toggle, wire open->commit, keystroke->commit
    proxy.reset_events()
    ep = subprocess.Popen([str(ELEPHANT_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _w in range(100):
        if (run_dir / "elephant" / "elephant.sock").exists():
            break
        time.sleep(0.01)
    wp = subprocess.Popen([str(WALKER_BIN), "--gapplication-service"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.2)

    mem_idle_before = read_proc_mem([wp.pid, ep.pid])
    mem_walker_before = read_proc_mem([wp.pid])
    mem_elephant_before = read_proc_mem([ep.pid])

    cli_open_ms: list[float] = []
    wire_open_ms: list[float] = []
    cli_close_ms: list[float] = []

    for i in range(warmup + trials):
        proxy.reset_events()
        t0 = time.perf_counter_ns()
        r = subprocess.run([str(WALKER_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        t_cli = time.perf_counter_ns()
        t_commit = proxy.wait_commit_after(t0, timeout_s=2.0)
        if r.returncode == 0 and t_commit is not None and i >= warmup:
            cli_open_ms.append((t_cli - t0) / 1e6)
            wire_open_ms.append((t_commit - t0) / 1e6)
        time.sleep(0.08)

        # Close
        tc0 = time.perf_counter_ns()
        subprocess.run([str(WALKER_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        tc1 = time.perf_counter_ns()
        if i >= warmup:
            cli_close_ms.append((tc1 - tc0) / 1e6)
        time.sleep(0.08)

    # 3. Keystroke -> frame commit latency (external wire injection)
    # Linux evdev keycodes: f=33, i=23, r=19, e=18, o=24, x=45, Backspace=14, g=34, h=35, s=31, t=20
    key_seq = [33, 23, 19, 18, 33, 24, 45, 14, 14, 14, 14, 14, 14, 14] * 3  # 42 keys
    key_commit_ms: list[float] = []
    proxy.reset_events()
    t_open = time.perf_counter_ns()
    subprocess.run([str(WALKER_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    proxy.wait_enter_after(t_open, timeout_s=2.0)
    time.sleep(0.15)
    for idx, kc in enumerate(key_seq):
        proxy.reset_events()
        t_k = proxy.inject_key(kc, True)
        if t_k is None:
            break
        t_c = proxy.wait_commit_after(t_k, timeout_s=1.0)
        proxy.inject_key(kc, False)
        if t_c is not None and idx >= 4:  # skip first 4 keys as warmup
            key_commit_ms.append((t_c - t_k) / 1e6)
        time.sleep(0.06)

    # Close and let memory settle
    subprocess.run([str(WALKER_BIN)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.5)
    mem_idle_after = read_proc_mem([wp.pid, ep.pid])
    mem_walker_after = read_proc_mem([wp.pid])
    mem_elephant_after = read_proc_mem([ep.pid])

    wp.terminate()
    ep.terminate()
    try:
        wp.wait(timeout=2)
        ep.wait(timeout=2)
    except subprocess.TimeoutExpired:
        wp.kill()
        ep.kill()
    proxy.close()

    return {
        "gsk_renderer": gsk_renderer,
        "cold_start_ms": summarize(cold_ms),
        "cli_toggle_open_ms": summarize(cli_open_ms),
        "cli_toggle_close_ms": summarize(cli_close_ms),
        "wire_warm_open_to_commit_ms": summarize(wire_open_ms),
        "wire_keystroke_to_commit_ms": summarize(key_commit_ms),
        "mem_idle_before": mem_idle_before,
        "mem_idle_after": mem_idle_after,
        "mem_walker_after": mem_walker_after,
        "mem_elephant_after": mem_elephant_after,
    }


def bench_bloodwalker(
    base_env: dict[str, str],
    upstream_wl: str,
    run_dir: pathlib.Path,
    with_t3: bool,
    warmup: int = 5,
    trials: int = 30,
) -> dict[str, Any]:
    tag = "with_t3" if with_t3 else "parity_no_t3"
    proxy_sock = str(run_dir / f"wl-proxy-bw-{tag}")
    proxy = WaylandWireProxy(proxy_sock, upstream_wl)
    env = base_env.copy()
    env["WAYLAND_DISPLAY"] = proxy_sock
    bw_run = run_dir / f"bw-run-{tag}"
    bw_run.mkdir(parents=True, exist_ok=True)
    env["XDG_RUNTIME_DIR"] = str(bw_run)
    if not with_t3:
        fake_home = run_dir / f"bw-home-{tag}"
        fake_home.mkdir(parents=True, exist_ok=True)
        env["HOME"] = str(fake_home)
    else:
        env["HOME"] = os.environ["HOME"]

    # 1. Cold start benchmark (5 fresh runs: start bloodwalkerd + open -> first commit)
    cold_ms: list[float] = []
    for _ in range(5):
        proxy.reset_events()
        for f in ["bloodwalker.sock", "bloodwalker.lock"]:
            p = bw_run / f
            if p.exists():
                p.unlink()
        t0 = time.perf_counter_ns()
        dp = subprocess.Popen([str(BW_DAEMON)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _w in range(200):
            if (bw_run / "bloodwalker.sock").exists():
                break
            time.sleep(0.002)
        subprocess.run([str(BW_CLI), "open"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        t_commit = proxy.wait_commit_after(t0, timeout_s=2.0)
        if t_commit is not None:
            cold_ms.append((t_commit - t0) / 1e6)
        subprocess.run([str(BW_CLI), "quit"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            dp.wait(timeout=2)
        except subprocess.TimeoutExpired:
            dp.kill()
        time.sleep(0.1)

    # 2. Persistent daemon run
    proxy.reset_events()
    dp = subprocess.Popen([str(BW_DAEMON)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _w in range(200):
        if (bw_run / "bloodwalker.sock").exists():
            break
        time.sleep(0.005)
    time.sleep(0.6)

    mem_idle_before = read_proc_mem([dp.pid])

    cli_open_ms: list[float] = []
    wire_open_ms: list[float] = []
    cli_close_ms: list[float] = []

    for i in range(warmup + trials):
        proxy.reset_events()
        t0 = time.perf_counter_ns()
        r = subprocess.run([str(BW_CLI), "toggle"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        t_cli = time.perf_counter_ns()
        t_commit = proxy.wait_commit_after(t0, timeout_s=2.0)
        if r.returncode == 0 and t_commit is not None and i >= warmup:
            cli_open_ms.append((t_cli - t0) / 1e6)
            wire_open_ms.append((t_commit - t0) / 1e6)
        time.sleep(0.08)

        tc0 = time.perf_counter_ns()
        subprocess.run([str(BW_CLI), "toggle"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        tc1 = time.perf_counter_ns()
        if i >= warmup:
            cli_close_ms.append((tc1 - tc0) / 1e6)
        time.sleep(0.08)

    # 3. Keystroke -> frame commit latency (identical evdev sequence & wire injection!)
    key_seq = [33, 23, 19, 18, 33, 24, 45, 14, 14, 14, 14, 14, 14, 14] * 3  # 42 keys
    key_commit_ms: list[float] = []
    proxy.reset_events()
    t_open = time.perf_counter_ns()
    subprocess.run([str(BW_CLI), "open"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    proxy.wait_enter_after(t_open, timeout_s=2.0)
    time.sleep(0.15)
    for idx, kc in enumerate(key_seq):
        proxy.reset_events()
        t_k = proxy.inject_key(kc, True)
        if t_k is None:
            break
        t_c = proxy.wait_commit_after(t_k, timeout_s=1.0)
        proxy.inject_key(kc, False)
        if t_c is not None and idx >= 4:
            key_commit_ms.append((t_c - t_k) / 1e6)
        time.sleep(0.06)

    subprocess.run([str(BW_CLI), "close"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.5)
    mem_idle_after = read_proc_mem([dp.pid])
    stats_out = subprocess.check_output([str(BW_CLI), "stats"], env=env, text=True).strip()

    subprocess.run([str(BW_CLI), "quit"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        dp.wait(timeout=2)
    except subprocess.TimeoutExpired:
        dp.kill()
    proxy.close()

    return {
        "with_t3": with_t3,
        "cold_start_ms": summarize(cold_ms),
        "cli_toggle_open_ms": summarize(cli_open_ms),
        "cli_toggle_close_ms": summarize(cli_close_ms),
        "wire_warm_open_to_commit_ms": summarize(wire_open_ms),
        "wire_keystroke_to_commit_ms": summarize(key_commit_ms),
        "mem_idle_before": mem_idle_before,
        "mem_idle_after": mem_idle_after,
        "daemon_stats": json.loads(stats_out) if stats_out.startswith("{") else stats_out,
    }


def main() -> None:
    run_dir = pathlib.Path(tempfile.mkdtemp(prefix="bw-compare-"))
    try:
        dbus_cfg = run_dir / "dbus.conf"
        make_clean_dbus_config(dbus_cfg)
        dbus_proc, dbus_addr = start_clean_dbus(dbus_cfg)
        xvfb, niri, wl_sock, niri_sock = start_isolated_niri(run_dir)

        base_env = os.environ.copy()
        base_env["PATH"] = f"{BENCH_DIR / 'bin'}:{base_env.get('PATH', '')}"
        base_env["DBUS_SESSION_BUS_ADDRESS"] = dbus_addr
        base_env["XDG_RUNTIME_DIR"] = str(run_dir)
        base_env["XDG_CONFIG_HOME"] = str(BENCH_DIR / "cfg")
        base_env["XDG_DATA_HOME"] = str(BENCH_DIR / "data")
        base_env["XDG_CACHE_HOME"] = str(BENCH_DIR / "cache")
        base_env["NIRI_SOCKET"] = niri_sock

        print("Running bloodwalker (parity: apps + clipboard + calc + windows + system)...", flush=True)
        bw_parity = bench_bloodwalker(base_env, wl_sock, run_dir, with_t3=False)

        print("Running bloodwalker (full: +992 live T3 Code threads)...", flush=True)
        bw_full = bench_bloodwalker(base_env, wl_sock, run_dir, with_t3=True)

        print("Running Walker + Elephant (GSK_RENDERER=cairo, clean D-Bus, 4 matching providers)...", flush=True)
        walker_cairo = bench_walker(base_env, wl_sock, run_dir, gsk_renderer="cairo")

        # Static footprint measurements
        walker_min_bytes = (
            (BENCH_DIR / "walker-root/usr/bin/walker").stat().st_size
            + (BENCH_DIR / "elephant/elephant-linux-amd64").stat().st_size
            + sum(p.stat().st_size for p in ELEPHANT_PROVIDERS.glob("*.so"))
        )
        bw_bytes = BW_CLI.stat().st_size + BW_DAEMON.stat().st_size + BW_TOOL.stat().st_size

        # 10,000-item blood_fff standalone benchmark
        fff_out = subprocess.check_output(
            [str(BW_TOOL), "bench", "--items", "10000", "--iters", "200"], text=True
        )

        results = {
            "meta": {
                "cpu": "AMD Ryzen 5 4600H (6C/12T, Zen 2)",
                "kernel": platform.release(),
                "compositor": "niri 26.04 (isolated Xvfb 1920x1080, transparent Wayland wire proxy)",
                "walker_version": "2.17.2",
                "elephant_version": "2.22.1 (4 matching providers: desktopapplications, clipboard, calc, windows)",
                "bloodwalker_commit": subprocess.check_output(["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"], text=True).strip(),
                "trials_warm": 30,
                "warmup_warm": 5,
                "trials_cold": 5,
                "keystrokes_measured": 38,
            },
            "static": {
                "walker_elephant_4_providers_bytes": walker_min_bytes,
                "walker_elephant_11_pkg_arch_bytes": 258086000,
                "bloodwalker_3_binaries_bytes": bw_bytes,
                "bloodwalker_cli_bytes": BW_CLI.stat().st_size,
                "bloodwalkerd_bytes": BW_DAEMON.stat().st_size,
                "walker_ldd_count": count_ldd(BENCH_DIR / "walker-root/usr/bin/walker"),
                "bloodwalker_cli_ldd_count": count_ldd(BW_CLI),
                "bloodwalkerd_ldd_count": count_ldd(BW_DAEMON),
            },
            "walker_cairo": walker_cairo,
            "bloodwalker_parity": bw_parity,
            "bloodwalker_with_t3": bw_full,
            "blood_fff_10k_raw": fff_out,
        }

        out_path = ROOT / "docs" / "bench-results.json"
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
        print(f"\nSaved full results to {out_path}")
        print(json.dumps({
            "static": results["static"],
            "walker_cairo": walker_cairo,
            "bloodwalker_parity": {k: v for k, v in bw_parity.items() if k != "daemon_stats"},
            "bloodwalker_with_t3": {k: v for k, v in bw_full.items() if k != "daemon_stats"},
        }, indent=2))
    finally:
        for p in [locals().get("niri"), locals().get("xvfb"), locals().get("dbus_proc")]:
            if p is not None:
                p.terminate()
                try:
                    p.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    p.kill()
        shutil.rmtree(run_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
