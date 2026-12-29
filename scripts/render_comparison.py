#!/usr/bin/env python3
"""Render docs/assets/walker-vs-bloodwalker.png from docs/bench-results.json.

Every number in the figure, including the ratios, is computed from the JSON that
scripts/bench_compare.py writes. Needs rsvg-convert, Noto Sans and Noto Sans Mono.
"""

import json
import pathlib
import subprocess
from html import escape

ROOT = pathlib.Path(__file__).resolve().parent.parent
DATA = ROOT / "docs" / "bench-results.json"
OUT = ROOT / "docs" / "assets" / "walker-vs-bloodwalker.png"

BLOOD_VERSION = "0.0.19"  # Not recorded in bench-results.json.

WIDTH, HEIGHT = 1400, 900
MARGIN = 48
GUTTER = 64
COL_W = (WIDTH - 2 * MARGIN - GUTTER) / 2
COL_2 = MARGIN + COL_W + GUTTER

# GitHub Primer light tokens.
SURFACE, BORDER, GRID, BASELINE = "#ffffff", "#d0d7de", "#eaeef2", "#afb8c1"
INK, MUTED = "#1f2328", "#57606a"
WALKER, BLOODWALKER, BLOODWALKER_T3 = "#8c959f", "#0969da", "#54aeff"

BAR_H, BAR_GAP = 18, 4

svg: list[str] = []


def text(x, y, content, size=16, fill=INK, weight=400, anchor="start", mono=False):
    """Text with a surface-colored halo, so gridlines never run through glyphs."""
    family = "Noto Sans Mono" if mono else "Noto Sans"
    svg.append(
        f'<text x="{x:.1f}" y="{y:.1f}" font-family="{family}" font-size="{size}" '
        f'font-weight="{weight}" fill="{fill}" text-anchor="{anchor}" '
        f'stroke="{SURFACE}" stroke-width="6" stroke-linejoin="round" paint-order="stroke">{content}</text>'
    )


def line(x1, y1, x2, y2, color=GRID):
    svg.append(
        f'<path d="M{x1:.1f} {y1:.1f}L{x2:.1f} {y2:.1f}" stroke="{color}" '
        'stroke-width="1" shape-rendering="crispEdges"/>'
    )


def bar(x, y, width, color):
    """Bar with a square baseline end and a rounded data end."""
    width = max(width, 1.5)
    r = min(3, width / 2)
    svg.append(
        f'<path d="M{x:.1f} {y:.1f}h{width - r:.2f}a{r:.2f} {r:.2f} 0 0 1 {r:.2f} {r:.2f}'
        f'v{BAR_H - 2 * r:.2f}a{r:.2f} {r:.2f} 0 0 1 {-r:.2f} {r:.2f}h{-(width - r):.2f}z" '
        f'fill="{color}"/>'
    )


def ratio(old, new, word):
    value = old / new
    shown = f"{value:.0f}" if abs(value - round(value)) < 0.005 else f"{value:.1f}"
    return f"{shown}× {word}"


def panel_title(x, y, width, title, note):
    text(x, y, escape(title), 20, weight=700)
    text(x + width, y, escape(note), 15, MUTED, anchor="end")
    line(x, y + 14, x + width, y + 14, BORDER)


def metric(x, y, width, label, callout, bars, scale):
    """One labelled group. bars = [(value, color, value text, muted note)]."""
    text(x, y, escape(label), 16, weight=500)
    text(x + width, y, escape(callout), 16, weight=700, anchor="end")
    for i, (value, color, shown, note) in enumerate(bars):
        top = y + 10 + i * (BAR_H + BAR_GAP)
        length = value * scale
        bar(x, top, length, color)
        suffix = f'<tspan dx="10" font-size="14" fill="{MUTED}">{escape(note)}</tspan>' if note else ""
        text(x + max(length, 1.5) + 8, top + 14.5, escape(shown) + suffix, 16, mono=True)
    line(x, y + 7, x, y + 13 + len(bars) * (BAR_H + BAR_GAP) - BAR_GAP, BASELINE)


def axis(x, top, bottom, ticks, scale, unit):
    for tick in ticks:
        px = x + tick * scale
        if tick:
            line(px, top, px, bottom)
        shown = f"{tick} {unit}" if tick == ticks[-1] else str(tick)
        text(px, bottom + 18, shown, 14, MUTED, anchor="middle" if tick else "start", mono=True)


def render(d) -> str:
    walker, blood, blood_t3 = d["walker_cairo"], d["bloodwalker_parity"], d["bloodwalker_with_t3"]
    static, meta = d["static"], d["meta"]
    mib = lambda kib: kib / 1024

    # Header and legend.
    text(MARGIN, 66, "bloodwalker vs Walker + Elephant", 32, weight=700)
    text(
        MARGIN, 97,
        "External Wayland wire &amp; /proc/smaps_rollup benchmark · Niri 26.04 · "
        "AMD Ryzen 5 4600H · 4-provider parity",
        17, MUTED,
    )
    x = MARGIN
    for color, name, advance in (
        (WALKER, "Walker + Elephant", 186),
        (BLOODWALKER, "bloodwalker", 143),
        (BLOODWALKER_T3, "bloodwalker + 992 T3 Code threads indexed", 0),
    ):
        svg.append(f'<rect x="{x}" y="122" width="14" height="14" rx="3" fill="{color}"/>')
        text(x + 22, 134.5, escape(name), 16)
        x += advance

    # Latency.
    top = 186
    panel_title(MARGIN, top, COL_W, "Latency", "p50, ms · lower is better")
    first, pitch = top + 46, 82
    scale = 430 / 300
    axis(MARGIN, top + 14, first + 4 * pitch - 8, (0, 100, 200, 300), scale, "ms")
    for i, (label, key) in enumerate((
        ("Warm open → Wayland commit", "wire_warm_open_to_commit_ms"),
        ("Keystroke → Wayland commit", "wire_keystroke_to_commit_ms"),
        ("Toggle CLI wall time", "cli_toggle_open_ms"),
        ("Cold start → first commit", "cold_start_ms"),
    )):
        old, new = walker[key], blood[key]
        metric(
            MARGIN, first + i * pitch, COL_W, label, ratio(old["p50"], new["p50"], "faster"),
            [
                (s["p50"], color, f'{s["p50"]:.1f} ms', f'p95 {s["p95"]:.1f}')
                for s, color in ((old, WALKER), (new, BLOODWALKER))
            ],
            scale,
        )

    # Memory: three bars per group, so three groups fill the same height as four pairs.
    panel_title(COL_2, top, COL_W, "Idle memory after 30 open/close cycles", "MiB · lower is better")
    pitch_mem = 4 * pitch / 3
    scale = 500 / 160
    axis(COL_2, top + 14, first + 4 * pitch - 8, (0, 40, 80, 120, 160), scale, "MiB")
    for i, (label, key) in enumerate((
        ("RSS", "rss_kib"), ("PSS", "pss_kib"), ("Private dirty", "private_dirty_kib"),
    )):
        old, new, t3 = (mib(run["mem_idle_after"][key]) for run in (walker, blood, blood_t3))
        metric(
            COL_2, first + i * pitch_mem, COL_W, label, ratio(old, new, "less"),
            [
                (value, color, f"{value:.1f} MiB", "")
                for value, color in ((old, WALKER), (new, BLOODWALKER), (t3, BLOODWALKER_T3))
            ],
            scale,
        )

    # Footprint: mixed units, so each metric gets its own scale and no axis.
    top = 632
    full = WIDTH - 2 * MARGIN
    panel_title(MARGIN, top, full, "Footprint and dependencies",
                "each metric on its own scale · lower is better")
    gap = 56
    width = (full - 2 * gap) / 3
    disk_old = static["walker_elephant_4_providers_bytes"] / 2**20
    disk_new = static["bloodwalker_3_binaries_bytes"] / 2**20
    libs_old, libs_new = static["walker_ldd_count"], static["bloodwalker_cli_ldd_count"]
    threads_old, threads_new = (run["mem_idle_after"]["threads"] for run in (walker, blood))
    groups = (
        ("Disk size", "smaller", disk_old, disk_new, "{:.1f} MiB",
         "4 matching providers vs 3 binaries"),
        ("Client shared libraries (ldd)", "fewer", libs_old, libs_new, "{:d}",
         f'CLI needs libc.so.6 only; bloodwalkerd lists {static["bloodwalkerd_ldd_count"]}'),
        ("Idle threads", "fewer", threads_old, threads_new, "{:d}",
         "All processes, after use"),
    )
    for i, (label, word, old, new, fmt, note) in enumerate(groups):
        x = MARGIN + i * (width + gap)
        metric(
            x, top + 46, width, label, ratio(old, new, word),
            [(old, WALKER, fmt.format(old), ""), (new, BLOODWALKER, fmt.format(new), "")],
            (width - 104) / old,
        )
        text(x, top + 122, escape(note), 15, MUTED)

    # Methodology.
    line(MARGIN, 788, WIDTH - MARGIN, 788)
    elephant = meta["elephant_version"].split()[0]
    for i, row in enumerate((
        f'Walker {meta["walker_version"]} (GTK4/Cairo) + Elephant {elephant} (desktopapplications, '
        f"clipboard, calc, windows) vs bloodwalker (Blood {BLOOD_VERSION}).",
        f'Measured externally via Wayland wire proxy ({meta["trials_warm"]} warm cycles, '
        f'{meta["keystrokes_measured"]} keystrokes, {meta["trials_cold"]} cold starts) on isolated Niri 26.04.',
        "Both launchers use CPU rendering (Xvfb, no GPU). Method and raw data: docs/BENCHMARKS.md, "
        "docs/bench-results.json",
    )):
        text(MARGIN, 814 + i * 23, escape(row), 15, MUTED)

    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{HEIGHT}">'
        f'<rect x="0.5" y="0.5" width="{WIDTH - 1}" height="{HEIGHT - 1}" rx="6" '
        f'fill="{SURFACE}" stroke="{BORDER}"/>' + "\n".join(svg) + "</svg>"
    )


def main() -> None:
    document = render(json.loads(DATA.read_text(encoding="utf-8")))
    OUT.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(["rsvg-convert", "-o", str(OUT)], input=document.encode(), check=True)
    OUT.chmod(0o644)
    print(f"Wrote {OUT} ({WIDTH}x{HEIGHT}, {OUT.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
