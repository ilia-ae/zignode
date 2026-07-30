#!/usr/bin/env bash
# build_board.sh — build one board profile (optionally a channel variant), or all, in an ISOLATED
# build dir.
#
# Config is LAYERED (see docs/BOARDS.md): sdkconfig.defaults (base) -> boards/<board>.defaults
# -> variants/<variant>.defaults (release|beta|debug|dev). This maps a board to its chip target and
# composes that list, building into build.<board>[.<variant>]/ with its own sdkconfig — so a
# profile build never disturbs your working build/ or its Wi-Fi credentials.
#
# IMPORTANT: profiles are built ONE AT A TIME. Two idf.py builds for different chip targets running
# concurrently in the same repo corrupt the shared managed_components/ (the component manager
# rewrites it per target). `all` runs sequentially for that reason.
#
# Usage:
#   tools/build_board.sh <m5nanoh2|xiao_c6|xiao_c6_exp|all>[:<release|beta|debug|dev>] [idf.py args...]
#   tools/build_board.sh xiao_c6_exp:release
#   tools/build_board.sh all:beta
#   tools/build_board.sh xiao_c6 fullclean build
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
set -euo pipefail

declare -A TARGET=( [m5nanoh2]=esp32h2 [xiao_c6]=esp32c6 [xiao_c6_exp]=esp32c6 )

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

build_one() {
    local spec="$1"; shift
    local board="${spec%%:*}"
    local variant=""
    [ "$spec" != "$board" ] && variant="${spec#*:}"

    [ -n "${TARGET[$board]:-}" ] || { echo "unknown board: $board" >&2; exit 1; }

    local defaults="sdkconfig.defaults;boards/$board.defaults"
    # site.defaults (gitignored, see site.defaults.example) is appended LAST so a deployment's own
    # settings — Wi-Fi credentials, timezone, pump GPIOs, mDNS name — win over the firmware
    # defaults, the board profile and the channel. Without it every build would need those values
    # passed on the command line, which is how they end up committed by accident.
    local site="$root/site.defaults"
    local bd="build.$board"
    if [ -n "$variant" ]; then
        [ -f "variants/$variant.defaults" ] || { echo "unknown variant: $variant (release|beta|debug|dev)" >&2; exit 1; }
        defaults="$defaults;variants/$variant.defaults"
        bd="build.$board.$variant"
    fi
    [ -f "$site" ] && defaults="$defaults;$site"

    # SDKCONFIG_DEFAULTS seeds sdkconfig only when it does NOT exist yet; afterwards the generated
    # file is treated as the user's own and defaults are never re-applied. So an edited layer looks
    # silently ignored. Regenerate when any layer is newer than the config it produced.
    #
    # Kconfig itself is in that list, and it is not there for symmetry. A NEW option's `default` is
    # only consulted while a config is being generated, so adding one to Kconfig and rebuilding
    # leaves it absent from sdkconfig entirely — the code guarded by it compiles away and the feature
    # is simply missing, with no warning anywhere. That was found the slow way: a new choice took
    # effect only after an unrelated defaults file happened to be touched.
    if [ -f "$root/$bd/sdkconfig" ]; then
        for f in sdkconfig.defaults "boards/$board.defaults" \
                 ${variant:+"variants/$variant.defaults"} ${site:+"$site"} \
                 components/zignode/Kconfig; do
            [ -f "$f" ] || continue
            if [ "$f" -nt "$root/$bd/sdkconfig" ]; then
                echo "--- $f changed -> regenerating $bd/sdkconfig ---"
                rm -f "$root/$bd/sdkconfig"
                break
            fi
        done
    fi

    echo "=== $board${variant:+ [$variant]} (${TARGET[$board]}) -> $bd ==="
    local args=("$@"); [ ${#args[@]} -eq 0 ] && args=(build)
    # IDF_TARGET is exported as well as passed with -D: idf.py ABORTS when the command line and the
    # environment disagree, and some callers pre-set it. espressif/esp-idf-ci-action, for instance,
    # defaults IDF_TARGET=esp32 — which is why a matrix job (one target per job) passed while the
    # release job, which builds every board in ONE job, failed with "not consistent with target
    # 'esp32' in the environment". Setting it per invocation makes the script independent of that.
    IDF_TARGET="${TARGET[$board]}" idf.py -B "$bd" \
        -DIDF_TARGET="${TARGET[$board]}" \
        -DSDKCONFIG="$root/$bd/sdkconfig" \
        -DSDKCONFIG_DEFAULTS="$defaults" \
        "${args[@]}"
}

spec="${1:-}"; shift || true
case "${spec%%:*}" in
    all)
        variant="${spec#all}"                                     # ":beta" or ""
        for b in m5nanoh2 xiao_c6 xiao_c6_exp; do build_one "$b$variant" "$@"; done   # sequential on purpose
        ;;
    m5nanoh2|xiao_c6|xiao_c6_exp)
        build_one "$spec" "$@"
        ;;
    *)
        echo "usage: $0 <m5nanoh2|xiao_c6|xiao_c6_exp|all>[:<release|beta|debug|dev>] [idf.py args...]" >&2
        exit 1
        ;;
esac
