#!/usr/bin/env python3
"""Render the Walker + Elephant vs bloodwalker comparison graphic to PNG."""

import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "assets" / "walker-vs-bloodwalker.png"

SVG = r'''<svg xmlns="http://www.w3.org/2000/svg" width="1440" height="880" viewBox="0 0 1440 880">
  <defs>
    <style>
      .sans { font-family: "Noto Sans", sans-serif; }
      .mono { font-family: "Noto Sans Mono", monospace; }
    </style>
    <linearGradient id="bgGrad" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0%" stop-color="#1a1a1d"/>
      <stop offset="100%" stop-color="#141416"/>
    </linearGradient>
    <linearGradient id="barYellow" x1="0" y1="0" x2="1" y2="0">
      <stop offset="0%" stop-color="#ffdd33"/>
      <stop offset="100%" stop-color="#ffe873"/>
    </linearGradient>
    <linearGradient id="barMuted" x1="0" y1="0" x2="1" y2="0">
      <stop offset="0%" stop-color="#52373a"/>
      <stop offset="100%" stop-color="#7c4248"/>
    </linearGradient>
  </defs>

  <!-- Outer card -->
  <rect x="8" y="8" width="1424" height="864" rx="22" fill="url(#bgGrad)" stroke="#3e3e44" stroke-width="2"/>

  <!-- Header -->
  <text x="52" y="68" class="sans" font-size="34" font-weight="700" fill="#e4e4ef">
    Walker + Elephant <tspan fill="#7c8796" font-weight="400">vs</tspan> <tspan fill="#ffdd33">bloodwalker</tspan>
  </text>
  <text x="52" y="98" class="sans" font-size="16" fill="#95a99f">
    Same Arch Linux + Wayland + Niri machine (AMD Zen 2) · Real package sizes and release benchmarks
  </text>

  <!-- Top-right pill -->
  <rect x="974" y="42" width="414" height="40" rx="10" fill="#252529" stroke="#50505a" stroke-width="1.5"/>
  <circle cx="998" cy="62" r="5" fill="#ffdd33"/>
  <text x="1014" y="67" class="mono" font-size="14" font-weight="600" fill="#e4e4ef">Blood v0.0.19 · 0 std.Unsafe · 180 tests</text>

  <!-- Divider -->
  <line x1="52" y1="122" x2="1388" y2="122" stroke="#2c2c32" stroke-width="1.5"/>

  <!-- Section 1: Installed Disk Footprint -->
  <text x="52" y="158" class="sans" font-size="14" font-weight="700" fill="#ffdd33" letter-spacing="1.2">INSTALLED FOOTPRINT ON DISK</text>
  <text x="1388" y="158" text-anchor="end" class="mono" font-size="14" font-weight="700" fill="#ffdd33">71x smaller</text>

  <!-- Bar 1: Walker + Elephant -->
  <rect x="52" y="174" width="1336" height="68" rx="12" fill="#202024" stroke="#303038" stroke-width="1"/>
  <text x="72" y="201" class="sans" font-size="16" font-weight="600" fill="#e4e4ef">Walker + Elephant</text>
  <text x="234" y="201" class="mono" font-size="13" fill="#95a99f">walker (6.9 MiB) + elephant-bin &amp; 9 Go plugins (239.2 MiB)</text>
  <text x="1368" y="201" text-anchor="end" class="mono" font-size="18" font-weight="700" fill="#f43841">246.1 MiB</text>
  <rect x="72" y="214" width="1296" height="14" rx="7" fill="#2b2b31"/>
  <rect x="72" y="214" width="1296" height="14" rx="7" fill="url(#barMuted)"/>
  <rect x="1360" y="214" width="8" height="14" rx="4" fill="#f43841"/>

  <!-- Bar 2: bloodwalker -->
  <rect x="52" y="252" width="1336" height="68" rx="12" fill="#22211b" stroke="#665a24" stroke-width="1.5"/>
  <text x="72" y="279" class="sans" font-size="16" font-weight="700" fill="#ffdd33">bloodwalker</text>
  <text x="190" y="279" class="mono" font-size="13" fill="#c7d0cc">bloodwalker (0.36 MB) + bloodwalkerd (1.4 MB) + bloodwalker-tool (1.7 MB)</text>
  <text x="1368" y="279" text-anchor="end" class="mono" font-size="18" font-weight="700" fill="#ffdd33">3.5 MB</text>
  <rect x="72" y="292" width="1296" height="14" rx="7" fill="#2b2b31"/>
  <!-- Proportional width: 3.5 / 246.1 * 1296 = 18.4 px -->
  <rect x="72" y="292" width="20" height="14" rx="7" fill="url(#barYellow)"/>

  <!-- Section 2: Architecture & Stack Diff -->
  <text x="52" y="360" class="sans" font-size="14" font-weight="700" fill="#ffdd33" letter-spacing="1.2">STACK &amp; ARCHITECTURE COMPARISON</text>

  <!-- Left Card: Walker + Elephant -->
  <rect x="52" y="376" width="654" height="252" rx="14" fill="#202024" stroke="#34343c" stroke-width="1.5"/>
  <text x="76" y="410" class="sans" font-size="20" font-weight="700" fill="#c8cdd8">Walker + Elephant</text>
  <text x="682" y="410" text-anchor="end" class="mono" font-size="13" fill="#8b929e">11 packages · GTK4 + Go</text>
  <line x1="76" y1="424" x2="682" y2="424" stroke="#2f2f37" stroke-width="1"/>

  <text x="76" y="454" class="sans" font-size="13" font-weight="700" fill="#8b929e">WAYLAND &amp; UI</text>
  <text x="220" y="454" class="sans" font-size="15" fill="#d8dce6">GTK4, gtk4-layer-shell, Pango, Cairo, GLib</text>

  <text x="76" y="490" class="sans" font-size="13" font-weight="700" fill="#8b929e">BACKEND</text>
  <text x="220" y="490" class="sans" font-size="15" fill="#d8dce6">Separate Go daemon + 9 plugin binaries</text>

  <text x="76" y="526" class="sans" font-size="13" font-weight="700" fill="#8b929e">CLIENT LIBS</text>
  <text x="220" y="526" class="sans" font-size="15" fill="#d8dce6">Full GTK4 / GApplication shared library tree</text>

  <text x="76" y="562" class="sans" font-size="13" font-weight="700" fill="#8b929e">T3 CODE</text>
  <text x="220" y="562" class="sans" font-size="15" fill="#9ea6b2">No native thread index or deep-link focus</text>

  <text x="76" y="598" class="sans" font-size="13" font-weight="700" fill="#8b929e">CLIPBOARD</text>
  <text x="220" y="598" class="sans" font-size="15" fill="#d8dce6">External elephant-clipboard plugin (.gob)</text>

  <!-- Right Card: bloodwalker -->
  <rect x="734" y="376" width="654" height="252" rx="14" fill="#22211c" stroke="#ffdd33" stroke-width="1.5"/>
  <text x="758" y="410" class="sans" font-size="20" font-weight="700" fill="#ffdd33">bloodwalker</text>
  <text x="1364" y="410" text-anchor="end" class="mono" font-size="13" fill="#ffdd33">Pure Blood + minimal C FFI</text>
  <line x1="758" y1="424" x2="1364" y2="424" stroke="#474124" stroke-width="1"/>

  <text x="758" y="454" class="sans" font-size="13" font-weight="700" fill="#b8a856">WAYLAND &amp; UI</text>
  <text x="902" y="454" class="sans" font-size="15" fill="#f0f0f5">Custom Blood wire protocol + 2D SDF + FreeType</text>

  <text x="758" y="490" class="sans" font-size="13" font-weight="700" fill="#b8a856">BACKEND</text>
  <text x="902" y="490" class="sans" font-size="15" fill="#f0f0f5">One hot daemon (bloodwalkerd) + async worker</text>

  <text x="758" y="526" class="sans" font-size="13" font-weight="700" fill="#b8a856">CLIENT LIBS</text>
  <text x="902" y="526" class="mono" font-size="14" font-weight="600" fill="#ffdd33">libc.so.6 only <tspan class="sans" font-weight="400" fill="#f0f0f5">(1.8 ms toggle CLI)</tspan></text>

  <text x="758" y="562" class="sans" font-size="13" font-weight="700" fill="#b8a856">T3 CODE</text>
  <text x="902" y="562" class="sans" font-size="15" fill="#f0f0f5">RO SQLite WAL + authorizer + Niri window focus</text>

  <text x="758" y="598" class="sans" font-size="13" font-weight="700" fill="#b8a856">CLIPBOARD</text>
  <text x="902" y="598" class="sans" font-size="15" fill="#f0f0f5">Built-in Mod+V (text, PNG thumbs, pin, delete)</text>

  <!-- Section 3: Measured bloodwalker Performance -->
  <text x="52" y="668" class="sans" font-size="14" font-weight="700" fill="#ffdd33" letter-spacing="1.2">MEASURED BLOODWALKER PERFORMANCE (RELEASE BUILD)</text>

  <!-- 5 Metric Tiles: total width 1336, 4 gaps of 16 -> each tile width = (1336 - 64)/5 = 254.4 -->
  <!-- Tile 1 -->
  <rect x="52" y="684" width="254" height="128" rx="12" fill="#202024" stroke="#383842" stroke-width="1.2"/>
  <text x="72" y="712" class="sans" font-size="13" font-weight="600" fill="#96a6c8">WARM OPEN → COMMIT</text>
  <text x="72" y="756" class="mono" font-size="34" font-weight="700" fill="#ffdd33">2.91 ms</text>
  <text x="72" y="780" class="mono" font-size="12" fill="#e4e4ef">4.05 ms live on Niri</text>
  <text x="72" y="798" class="sans" font-size="12" fill="#95a99f">p50 · 6.32 ms to presentation</text>

  <!-- Tile 2 -->
  <rect x="322" y="684" width="254" height="128" rx="12" fill="#202024" stroke="#383842" stroke-width="1.2"/>
  <text x="342" y="712" class="sans" font-size="13" font-weight="600" fill="#96a6c8">KEYSTROKE → COMMIT</text>
  <text x="342" y="756" class="mono" font-size="34" font-weight="700" fill="#ffdd33">0.99 ms</text>
  <text x="342" y="780" class="mono" font-size="12" fill="#e4e4ef">1.32 ms @ 1.5x HiDPI</text>
  <text x="342" y="798" class="sans" font-size="12" fill="#95a99f">p50 · 120 Hz ready (&lt; 8 ms)</text>

  <!-- Tile 3 -->
  <rect x="592" y="684" width="254" height="128" rx="12" fill="#202024" stroke="#383842" stroke-width="1.2"/>
  <text x="612" y="712" class="sans" font-size="13" font-weight="600" fill="#96a6c8">UI SOFTWARE DRAW</text>
  <text x="612" y="756" class="mono" font-size="34" font-weight="700" fill="#ffdd33">0.26 ms</text>
  <text x="612" y="780" class="mono" font-size="12" fill="#e4e4ef">0.54 ms @ 1020×720</text>
  <text x="612" y="798" class="sans" font-size="12" fill="#95a99f">Pure Blood SDF + glyph atlas</text>

  <!-- Tile 4 -->
  <rect x="862" y="684" width="254" height="128" rx="12" fill="#202024" stroke="#383842" stroke-width="1.2"/>
  <text x="882" y="712" class="sans" font-size="13" font-weight="600" fill="#96a6c8">10K FUZZY SEARCH</text>
  <text x="882" y="756" class="mono" font-size="34" font-weight="700" fill="#ffdd33">0.17 ms</text>
  <text x="882" y="780" class="mono" font-size="12" fill="#e4e4ef">0.43 ms p99 · 0 allocs</text>
  <text x="882" y="798" class="sans" font-size="12" fill="#95a99f">blood_fff SIMD + UTF-8 fold</text>

  <!-- Tile 5 -->
  <rect x="1132" y="684" width="256" height="128" rx="12" fill="#202024" stroke="#383842" stroke-width="1.2"/>
  <text x="1152" y="712" class="sans" font-size="13" font-weight="600" fill="#96a6c8">IDLE DAEMON MEMORY</text>
  <text x="1152" y="756" class="mono" font-size="34" font-weight="700" fill="#ffdd33">16.8 MiB</text>
  <text x="1152" y="780" class="mono" font-size="12" fill="#e4e4ef">10.0 MiB PSS · 5.9 dirty</text>
  <text x="1152" y="798" class="sans" font-size="12" fill="#95a99f">Hot index: 1.2k+ entries</text>

  <!-- Footer -->
  <text x="52" y="848" class="sans" font-size="12.5" fill="#7c858f">
    Disk footprint comes directly from pacman removal of walker + 10 elephant-*-bin packages vs compiled bloodwalker release binaries.
  </text>
  <text x="1388" y="848" text-anchor="end" class="mono" font-size="12.5" fill="#7c858f">
    github.com/fgonzalezurriola/bloodwalker
  </text>
</svg>
'''

def main() -> None:
    OUT.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(suffix=".svg", mode="w", encoding="utf-8", delete=True) as f:
        f.write(SVG)
        f.flush()
        subprocess.run(
            ["rsvg-convert", "-w", "1440", "-h", "880", "-o", str(OUT), f.name],
            check=True,
        )
    print(f"Wrote {OUT} ({OUT.stat().st_size} bytes)")

if __name__ == "__main__":
    main()
