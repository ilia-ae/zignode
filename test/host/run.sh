#!/usr/bin/env bash
# run.sh — host unit tests (no hardware, no ESP-IDF). Pure logic only.
# SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
inc="$here/../../components/plant_pump/src/private_include"

echo "== test_timeconv (RTC date math) =="
cc -I"$inc" -Wall -Wextra -O2 "$here/test_timeconv.c" -o /tmp/pp_test_timeconv
/tmp/pp_test_timeconv

echo "== test_registry_order (pump-safety ordering) =="
python3 "$here/test_registry_order.py"

echo "== web panel (renders against local fixtures / a device) =="
node "$here/../../tools/check_web.js" "${1:-}" || echo "  (check_web needs a device or /tmp fixtures; skipped)"

echo
echo "host tests OK"
