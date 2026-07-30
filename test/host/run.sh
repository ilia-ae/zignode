#!/usr/bin/env bash
# run.sh — host unit tests (no hardware, no ESP-IDF). Pure logic only.
# SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
inc="$here/../../components/zignode/src/private_include"

echo "== test_timeconv (RTC date math) =="
cc -I"$inc" -Wall -Wextra -O2 "$here/test_timeconv.c" -o /tmp/zn_test_timeconv
/tmp/zn_test_timeconv

echo "== test_registry_order (pump-safety ordering) =="
python3 "$here/test_registry_order.py"

echo "== status fixture is current and synthetic =="
# --check both regenerates nothing and fails on a stale fixture, and its guard rejects any value
# that could be a real MAC or a non-documentation IP — the leak that got here by hand once.
python3 "$here/../../tools/gen_status_fixture.py" --check

echo "== web panel (renders against repo fixtures / a device) =="
# No `|| echo skipped` here. That swallowed EVERY non-zero exit, so a genuinely broken panel — the
# exact failure this check exists to catch — reported itself as "skipped" and the suite stayed green.
# Fixtures are committed under test/host/fixtures/, so there is no longer a legitimate reason to skip.
node "$here/../../tools/check_web.js" "${1:-}"

echo
echo "host tests OK"
