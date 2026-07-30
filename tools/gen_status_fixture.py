#!/usr/bin/env python3
"""gen_status_fixture.py — regenerate test/host/fixtures/status.json.

Field NAMES are read from web_ui.c's own status format string, so the fixture cannot fall behind what
the firmware emits. Field VALUES come from the table below and are deliberately synthetic.

WHY THE GUARD AT THE BOTTOM EXISTS. The first version of this fixture was hand-assembled, and real
values got pasted into it from a live device's serial log — including the Wi-Fi **BSSID** of the
author's own access point. A BSSID is the primary lookup key for public Wi-Fi geolocation databases
(WiGLE, and the platform location services), so publishing one next to a real name resolves an
approximate physical location. It survived a leak scan and was caught by a separate audit.

Remembering not to do that again is not a fix. So this script REFUSES to write a fixture containing
an address that could be real: MACs must have the locally-administered bit set (no such address is
ever assigned to hardware, so no database can hold one), and IPv4 literals must come from the ranges
RFC 5737 reserves for documentation. A real value pasted in here fails the run.

    tools/gen_status_fixture.py            # rewrite the fixture
    tools/gen_status_fixture.py --check    # verify it is current, change nothing (for CI)

SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
"""

import io
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "components/zignode/src/web_ui.c")
OUT = os.path.join(ROOT, "test/host/fixtures/status.json")

# RFC 5737 TEST-NET-1 for addresses, RFC 7042 locally-administered space for the MAC. Chosen over
# 192.168.x on purpose: 192.168.x is somebody's real network somewhere, these ranges are nobody's.
NET = {"ip": "192.0.2.50", "gw": "192.0.2.1", "mask": "255.255.255.0",
       "wifi_bssid": "02:00:00:00:00:01", "wifi_ssid": "example-ap", "ping_target": "192.0.2.1"}

# Values the panel actually branches on. An all-zero fixture renders none of the interesting paths,
# which is how a card can "pass" while being blank.
VALUES = {
    "version": "2.0.0", "app_sha": "0000000000000000", "idf_ver": "v5.4.4",
    "epoch_ms": 1785283200000, "local_time": "2026-07-29 05:00:00", "utc_offset": 18000,
    "pump": 0, "automation": 1, "engine": 0, "veto": 0,
    "moisture": 42, "moisture_age": 30, "moisture_src": 1,
    "total_run_s": 312, "energy_wh": 4, "uptime": 1830, "serial": 7, "events": 24,
    "heap": 184320, "heap_min": 170000, "heap_total": 331776, "heap_largest": 131072,
    "cpu_pct": 11, "temp_dc": 274, "have_temp": 1, "reset_reason": 3,
    "zb_joined": 1, "zb_role": "router", "zb_pan": 4660, "zb_short": 4369,
    "wifi_state": 2, "wifi_rssi": -54, "wifi_channel": 6, "wifi_phy": "HE20",
    "mdns": "zignode", "antenna_ext": 0, "web_autostart": 1, "wifi_held": 0,
    "oled": 1, "oled_flip": 0, "oled_auto": 0, "tz": "<+05>-5", "time_src": 3, "time_age": 12,
    # climate + air quality
    "env": 1, "env_t": 2254, "env_rh": 35066, "env_p": 91736, "gas_ohm": 21300,
    "gas_valid": 1, "env_age": 8,
    "iaq": 53, "iaq_pct": 90, "iaq_acc": 3, "eco2": 484, "bvoc": 606,
    "iaq_base": 28817, "iaq_warmup": 0,
    # voice
    "asr": 1, "asr_id": 0x30, "asr_text": "ok", "asr_age": 4, "asr_count": 7,
    "asr_stray": 0, "asr_wake": 11, "asr_gated": 1,
    "asr_log": [{"id": 0x30, "t": "ok", "age": 4}, {"id": 0xFF, "t": "hi, M five", "age": 7},
                {"id": 0x14, "t": "turn on", "age": 41}, {"id": 0x13, "t": "stop", "age": 95}],
}
VALUES.update(NET)


def fields_from_firmware():
    """Every "name":%conv pair in h_status(), in the order the firmware emits them."""
    src = io.open(SRC, encoding="utf-8").read()
    i = src.index("static esp_err_t h_status")
    body = src[i:src.index("\n}\n", i)]
    joined = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', body)).replace('\\"', '"')
    return re.findall(r'"([a-z_0-9]+)":\s*("?)(%[-+ #0-9.]*(?:ll|l|h)?[diuxXsfgc])', joined)


def build():
    out = {}
    for name, quoted, conv in fields_from_firmware():
        out[name] = "x" if (quoted or conv.endswith("s")) else 0
    out.update(VALUES)
    return out


MAC_RE = re.compile(r"^([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}$")
IP_RE = re.compile(r"^\d{1,3}(\.\d{1,3}){3}$")
DOC_NETS = ("192.0.2.", "198.51.100.", "203.0.113.")     # RFC 5737
ALLOW_IP = ("255.255.255.0", "0.0.0.0")                  # a mask is not an address


def guard(obj, path="status"):
    """Refuse to emit anything that could be a real address. See the module docstring."""
    problems = []
    if isinstance(obj, dict):
        for k, v in obj.items():
            problems += guard(v, f"{path}.{k}")
    elif isinstance(obj, list):
        for n, v in enumerate(obj):
            problems += guard(v, f"{path}[{n}]")
    elif isinstance(obj, str):
        if MAC_RE.match(obj):
            # bit 1 of the first octet is the locally-administered flag; set means "never assigned
            # to real hardware", so it cannot appear in a geolocation or vendor database.
            if not (int(obj.split(":")[0], 16) & 0x02):
                problems.append(f"{path}: {obj} is a globally-unique MAC — could be a real device")
        elif IP_RE.match(obj) and obj not in ALLOW_IP:
            if not obj.startswith(DOC_NETS):
                problems.append(f"{path}: {obj} is not in an RFC 5737 documentation range")
    return problems


def main():
    data = build()
    if problems := guard(data):
        print("REFUSING to write the fixture — these values could be real:", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1

    text = json.dumps(data, indent=1, sort_keys=True) + "\n"
    if "--check" in sys.argv:
        cur = io.open(OUT, encoding="utf-8").read() if os.path.exists(OUT) else ""
        if cur != text:
            print(f"{OUT} is stale — run tools/gen_status_fixture.py", file=sys.stderr)
            return 1
        print(f"  {os.path.relpath(OUT, ROOT)} is current ({len(data)} fields)")
        return 0

    io.open(OUT, "w", encoding="utf-8").write(text)
    print(f"  wrote {os.path.relpath(OUT, ROOT)}: {len(data)} fields from web_ui.c, values synthetic")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
