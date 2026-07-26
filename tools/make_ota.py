#!/usr/bin/env python3
"""Wrap an ESP-IDF application binary in a ZCL OTA Upgrade image file.

Zigbee2MQTT / zigbee-herdsman will not touch a raw .bin: it parses the file, asserts the OTA
Upgrade File Identifier 0x0BEEF11E, and reads the manufacturer code, image type and file
version straight out of that header. The header is therefore what decides which device an
image is offered to — get it wrong and a coordinator hands an ESP32-C6 image to an ESP32-H2.

Everything comes out of ONE build directory: the binary from project_description.json and the
OTA identity from config/sdkconfig.json, both written by the build that produced the binary.
That is deliberate. Reading the top-level sdkconfig instead would let a stale file describe a
binary it did not build — an .ota whose header disagrees with what the device reports is
either never offered or offered forever.

Usage:
    tools/make_ota.py --build-dir build --out dist/plant-pump-c6-1.1.0.ota

Layout produced (ZCL 11.4, one sub-element):
    offset  size  field
    0       4     0x0BEEF11E  OTA upgrade file identifier
    4       2     header version (0x0100)
    6       2     header length (56)
    8       2     field control (0 -> no optional fields)
    10      2     manufacturer code
    12      2     image type
    14      4     file version
    18      2     Zigbee stack version (2 = ZigBee Pro)
    20      32    header string (free text, NUL padded)
    52      4     total image size (header + sub-elements)
    56      2     tag id 0x0000 (upgrade image)
    58      4     tag length
    62      ...   the .bin payload

SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
"""

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

OTA_MAGIC = 0x0BEEF11E
HEADER_VERSION = 0x0100
HEADER_LENGTH = 56
ZIGBEE_STACK_PRO = 0x0002
TAG_UPGRADE_IMAGE = 0x0000


def load_build(build_dir: Path) -> dict:
    """Read the binary and the OTA identity out of one build directory."""
    desc_path = build_dir / "project_description.json"
    cfg_path = build_dir / "config" / "sdkconfig.json"
    for p in (desc_path, cfg_path):
        if not p.is_file():
            sys.exit(f"{p}: not found — is {build_dir} an ESP-IDF build directory?")

    desc = json.loads(desc_path.read_text())
    cfg = json.loads(cfg_path.read_text())

    if not cfg.get("PLANT_PUMP_ENABLE_OTA"):
        sys.exit(f"{cfg_path}: this build has OTA disabled — nothing to package")
    try:
        identity = {
            "image_type": cfg["PLANT_PUMP_OTA_IMAGE_TYPE"],
            "file_version": cfg["PLANT_PUMP_OTA_FILE_VERSION"],
        }
    except KeyError as e:
        sys.exit(f"{cfg_path}: missing {e.args[0]} — run 'idf.py reconfigure' and rebuild")

    binary = build_dir / desc["app_bin"]
    if not binary.is_file():
        sys.exit(f"{binary}: not found — build first")
    # A failed build leaves the previous binary in place next to a freshly written config, and
    # packaging that silently ships firmware nobody tested. Cheap to catch, expensive to miss.
    if cfg_path.stat().st_mtime > binary.stat().st_mtime + 1:
        sys.exit(f"{binary}: older than {cfg_path.name} — the last build did not finish, rebuild first")
    identity["payload"] = binary.read_bytes()
    identity["target"] = desc.get("target", cfg.get("IDF_TARGET", "unknown"))
    identity["app_version"] = desc.get("version", "")
    identity["binary"] = binary
    return identity


def build_ota(payload: bytes, manufacturer: int, image_type: int, file_version: int,
              header_string: str) -> bytes:
    total = HEADER_LENGTH + 6 + len(payload)          # 6 = sub-element tag id + length
    header = struct.pack(
        "<IHHHHHIH32sI",
        OTA_MAGIC, HEADER_VERSION, HEADER_LENGTH, 0,
        manufacturer, image_type, file_version, ZIGBEE_STACK_PRO,
        header_string.encode()[:32].ljust(32, b"\0"),
        total,
    )
    assert len(header) == HEADER_LENGTH, f"header is {len(header)} bytes, expected {HEADER_LENGTH}"
    return header + struct.pack("<HI", TAG_UPGRADE_IMAGE, len(payload)) + payload


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build-dir", required=True, type=Path,
                   help="ESP-IDF build directory (the binary AND its config come from here)")
    ap.add_argument("--out", required=True, type=Path, help="output .ota file")
    ap.add_argument("--manufacturer", default="0x131B",
                   help="manufacturer code; must match PUMP_MANUF_CODE (default 0x131B)")
    ap.add_argument("--header-string", default=None,
                   help="free-text header string (default: target + file version)")
    args = ap.parse_args()

    b = load_build(args.build_dir)
    manufacturer = int(args.manufacturer, 16) if args.manufacturer.lower().startswith("0x") \
        else int(args.manufacturer)
    header_string = args.header_string or f"plant_pump {b['target']} {b['file_version']:#010x}"

    image = build_ota(b["payload"], manufacturer, b["image_type"], b["file_version"], header_string)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(image)

    print(f"{args.out}")
    print(f"  from          {b['binary']}")
    print(f"  target        {b['target']}")
    print(f"  manufacturer  {manufacturer:#06x}")
    print(f"  image type    {b['image_type']:#06x}")
    print(f"  file version  {b['file_version']:#010x}  ({b['file_version']})")
    print(f"  payload       {len(b['payload'])} bytes")
    print(f"  total         {len(image)} bytes")
    print(f"  sha512        {hashlib.sha512(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
