#!/usr/bin/env bash
# build_board.sh — build one board profile (or all) in an ISOLATED build dir.
#
# Board selection is decoupled from the chip (see docs/BOARDS.md), so this maps a board name to
# its chip target + Kconfig profile fragment and builds into build.<board>/ with its own sdkconfig
# — so a profile build never disturbs your working `build/` or its Wi-Fi credentials.
#
# IMPORTANT: profiles are built ONE AT A TIME. Two idf.py builds for different chip targets running
# concurrently in the same repo corrupt the shared managed_components/ (the component manager
# rewrites it per target). `build_board.sh all` runs them sequentially for that reason.
#
# Usage:
#   tools/build_board.sh <m5nanoh2|xiao_c6|xiao_c6_exp|all> [extra idf.py args...]
#   tools/build_board.sh xiao_c6_exp fullclean build
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
set -euo pipefail

declare -A TARGET=( [m5nanoh2]=esp32h2 [xiao_c6]=esp32c6 [xiao_c6_exp]=esp32c6 )

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

build_one() {
    local board="$1"; shift
    local bd="build.$board"
    echo "=== $board (${TARGET[$board]}) -> $bd ==="
    local args=("$@"); [ ${#args[@]} -eq 0 ] && args=(build)
    idf.py -B "$bd" \
        -DIDF_TARGET="${TARGET[$board]}" \
        -DSDKCONFIG="$root/$bd/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/$board.defaults" \
        "${args[@]}"
}

board="${1:-}"; shift || true
case "$board" in
    all)
        for b in m5nanoh2 xiao_c6 xiao_c6_exp; do build_one "$b" "$@"; done   # sequential on purpose
        ;;
    m5nanoh2|xiao_c6|xiao_c6_exp)
        build_one "$board" "$@"
        ;;
    *)
        echo "usage: $0 <m5nanoh2|xiao_c6|xiao_c6_exp|all> [idf.py args...]" >&2
        exit 1
        ;;
esac
