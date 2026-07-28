#!/usr/bin/env bash
# make_device_icons.sh — generate the ZigNode device icons (Zigbee2MQTT / Home Assistant).
#
# One motif for the whole brand: the hexagon mesh node from the README banner, with a water drop
# for the flagship watering module, plus a chip badge so the three boards are distinguishable in
# a Z2M device list. Regenerate with:  docs/assets/make_device_icons.sh
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
set -euo pipefail
cd "$(dirname "$0")"

command -v rsvg-convert >/dev/null || { echo "needs rsvg-convert (brew install librsvg)" >&2; exit 1; }

emit() {                                   # emit <label> <outfile-stem>
    local label="$1" stem="$2"
    cat > "$stem.svg" <<SVG
<svg xmlns="http://www.w3.org/2000/svg" width="512" height="512" viewBox="0 0 512 512" role="img" aria-label="ZigNode $label">
  <defs>
    <linearGradient id="bg" x1="0" y1="0" x2="1" y2="1">
      <stop offset="0"    stop-color="#0f766e"/>
      <stop offset="0.55" stop-color="#155e75"/>
      <stop offset="1"    stop-color="#3730a3"/>
    </linearGradient>
    <linearGradient id="drop" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="#a7f3d0"/>
      <stop offset="1" stop-color="#34d399"/>
    </linearGradient>
    <radialGradient id="glow" cx="0.2" cy="0.15" r="0.9">
      <stop offset="0" stop-color="#ffffff" stop-opacity="0.18"/>
      <stop offset="1" stop-color="#ffffff" stop-opacity="0"/>
    </radialGradient>
  </defs>

  <rect width="512" height="512" rx="104" fill="url(#bg)"/>
  <rect width="512" height="512" rx="104" fill="url(#glow)"/>

  <g transform="translate(256,268)">
    <g fill="none" stroke="#7dd3fc" stroke-opacity="0.55" stroke-width="9" stroke-linecap="round">
      <line x1="0" y1="0" x2="126" y2="-112"/>
      <line x1="0" y1="0" x2="136" y2="102"/>
      <line x1="0" y1="0" x2="-131" y2="106"/>
    </g>
    <g fill="#7dd3fc" fill-opacity="0.9">
      <circle cx="126"  cy="-112" r="19"/>
      <circle cx="136"  cy="102"  r="19"/>
      <circle cx="-131" cy="106"  r="19"/>
    </g>
    <polygon points="112,0 56,-97 -56,-97 -112,0 -56,97 56,97"
             fill="#0b3b4a" fill-opacity="0.55" stroke="#a5f3fc" stroke-opacity="0.85" stroke-width="10"/>
    <path d="M0,-74 C 48,-10 48,31 0,64 C -48,31 -48,-10 0,-74 Z" fill="url(#drop)"/>
    <circle cx="-14" cy="9" r="14" fill="#ffffff" fill-opacity="0.55"/>
  </g>

  <g transform="translate(60,58)">
    <rect width="${3:-118}" height="62" rx="31" fill="#ffffff" fill-opacity="0.16" stroke="#a5f3fc" stroke-opacity="0.55" stroke-width="3"/>
    <text x="$(( ${3:-118} / 2 ))" y="42" text-anchor="middle"
          font-family="Helvetica Neue, Helvetica, Arial, sans-serif" font-weight="700" font-size="34"
          fill="#e0f2fe">$label</text>
  </g>
</svg>
SVG
    rsvg-convert -w 512 -h 512 "$stem.svg" -o "$stem.png"
    echo "  $stem.png"
}

emit "H2"  device-icon-h2      118
emit "C6"  device-icon-c6      118
emit "C6+" device-icon-c6exp   140
echo "done"
