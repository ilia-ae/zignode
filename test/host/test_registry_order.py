#!/usr/bin/env python3
# test_registry_order.py — assert the safety-critical registry ordering in zn_registry.c:
# no RADIO-band module (zigbee/time/health/wifi/ota_guard) may appear before a CORE-band module,
# because the core (incl. the pump-safety consumers) must be up before the radio.
# SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
import pathlib
import re
import sys

src = pathlib.Path(__file__).resolve().parents[2] / "components/zignode/src/zn_registry.c"
t = src.read_text()
m = re.search(r"s_modules\[\]\s*=\s*\{(.*?)\};", t, re.S)
if not m:
    print("  FAIL: s_modules[] not found")
    sys.exit(1)

mods = re.findall(r"&zn_mod_(\w+)", m.group(1))
RADIO = {"zigbee", "time", "health", "wifi", "ota_guard"}

print("  registry order:", " -> ".join(mods))

first_radio = next((i for i, x in enumerate(mods) if x in RADIO), len(mods))
core_after_radio = [x for x in mods[first_radio:] if x not in RADIO]
if core_after_radio:
    print("  FAIL: CORE module(s) after the RADIO band:", core_after_radio)
    sys.exit(1)
if not mods or mods[0] != "event_log":
    print("  FAIL: event_log must be first (records boot before anything)")
    sys.exit(1)

print("  ok   event_log first; CORE band precedes RADIO band — pump-safety ordering holds")
