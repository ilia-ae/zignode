#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov
#
# flash.sh — build+flash+monitor the M5NanoH2 over native USB-Serial-JTAG.
#   ./flash.sh                 # auto-detect the serial port (one board plugged in)
#   ./flash.sh /dev/cu.usbmodemXXXX   # or pass it explicitly
# Requires ESP-IDF v5.4 sourced first (`get_idf` / `. $IDF_PATH/export.sh`).
set -euo pipefail

command -v idf.py >/dev/null 2>&1 || {
  echo "error: idf.py not on PATH — run '. \$IDF_PATH/export.sh' (a.k.a. get_idf) first." >&2
  exit 1
}

PORT="${1:-}"

if [[ -z "$PORT" ]]; then
  # Native USB-Serial-JTAG enumerates as /dev/cu.usbmodem* on macOS,
  # /dev/ttyACM* on Linux.
  shopt -s nullglob
  candidates=(/dev/cu.usbmodem* /dev/ttyACM*)
  shopt -u nullglob

  if [[ ${#candidates[@]} -eq 0 ]]; then
    echo "error: no /dev/cu.usbmodem* (or /dev/ttyACM*) port found." >&2
    echo "Plug the M5NanoH2 in, or pass the port: $0 /dev/cu.usbmodemXXXX" >&2
    exit 1
  fi
  if [[ ${#candidates[@]} -gt 1 ]]; then
    echo "error: multiple serial ports found: ${candidates[*]}" >&2
    echo "Pass the right one explicitly: $0 <port>" >&2
    exit 1
  fi
  PORT="${candidates[0]}"
  echo "Auto-detected port: $PORT"
fi

echo "==> idf.py -p $PORT flash monitor  (Ctrl-] to exit the monitor)"
exec idf.py -p "$PORT" flash monitor
