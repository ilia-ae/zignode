#!/usr/bin/env python3
"""Stage an image in the *other* OTA slot as if a Zigbee OTA had just installed it.

Why this exists: the anti-brick claim in docs/OTA.md rests on ota_guard.c confirming a new
image only after it proves healthy — and on the bootloader reverting it otherwise. Testing
that over the air means sitting through a real Zigbee transfer, which measured **16-100 B/s**
on a busy network: hours for a 600 KB image. This puts the flash into exactly the state a
finished OTA leaves behind, in about ten seconds, so the gate and the rollback can be tested
for real as often as needed.

What it does NOT do: skip any of the logic under test. The bootloader, the PENDING_VERIFY
promotion, the gate and the rollback all run unchanged; only the byte transport is different.

    # confirm path: boots the new image, gate should confirm it within ~60 s
    tools/stage_pending_verify.py --port /dev/cu.usbmodem101 \\
        --build-dir build_next --slot 1

    # rollback path: same, then power-cycle BEFORE the gate confirms -> back to slot 0
    tools/stage_pending_verify.py --port ... --build-dir build_next --slot 1 --then-reset

`otatool.py switch_ota_partition` is not enough on its own: it rewrites only ota_seq and its
CRC and leaves ota_state untouched, so the slot boots as UNDEFINED and the bootloader never
arms rollback — the test would pass while proving nothing.

otadata layout (esp_ota_select_entry_t, 32 bytes, one per 4 KB sector):
    0   u32   ota_seq            boot slot = (ota_seq - 1) % app_count
    4   u8[20] seq_label
    24  u32   ota_state          0 = NEW  (bootloader promotes NEW -> PENDING_VERIFY)
    28  u32   crc                crc32(ota_seq) with 0xFFFFFFFF seed — over the SEQ only

SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
"""

import argparse
import binascii
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ESP_OTA_IMG_NEW = 0x0
OTADATA_SECTOR = 0x1000
ENTRY_FMT = "<I20sII"


def parse_partitions(csv_text: str) -> dict:
    """Pull the offsets we need out of gen_esp32part.py's CSV output."""
    out = {}
    for line in csv_text.splitlines():
        parts = [p.strip() for p in line.split(",")]
        if len(parts) < 4 or parts[0].startswith("#"):
            continue
        name, _type, _sub, offset = parts[0], parts[1], parts[2], parts[3]
        if name in ("otadata", "ota_0", "ota_1"):
            out[name] = int(offset, 16)
    return out


def otadata_blob(seq: int) -> bytes:
    """One valid entry in sector 0, sector 1 left erased so the choice is unambiguous."""
    crc = binascii.crc32(struct.pack("<I", seq), 0xFFFFFFFF) & 0xFFFFFFFF
    entry = struct.pack(ENTRY_FMT, seq, b"\xff" * 20, ESP_OTA_IMG_NEW, crc)
    blob = bytearray(b"\xff" * (2 * OTADATA_SECTOR))
    blob[0:len(entry)] = entry
    return bytes(blob)


def esptool(port: str, *args: str, reset_after: bool = False) -> None:
    """Write without resetting unless asked.

    esptool hard-resets at the end of every write by default, and that reset consumes the one
    PENDING_VERIFY boot this tool exists to observe: the device boots the staged image before
    a serial monitor can attach, and the NEXT reset then rolls it back. So the writes run with
    --after no_reset and the caller decides when the single meaningful boot happens.
    """
    after = [] if reset_after else ["--after", "no_reset"]
    cmd = [sys.executable, "-m", "esptool", "--port", port, *after, *args]
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", required=True)
    ap.add_argument("--build-dir", required=True, type=Path,
                    help="build directory holding the image to stage")
    ap.add_argument("--slot", type=int, default=1, choices=(0, 1),
                    help="OTA slot to stage into (default 1)")
    ap.add_argument("--table", type=Path, default=None,
                    help="partition-table.bin (default: <build-dir>/partition_table/…)")
    ap.add_argument("--then-reset", action="store_true",
                    help="reset immediately after writing, for the rollback test")
    args = ap.parse_args()

    desc = json.loads((args.build_dir / "project_description.json").read_text())
    app = args.build_dir / desc["app_bin"]
    if not app.is_file():
        sys.exit(f"{app}: not found — build first")

    table = args.table or (args.build_dir / "partition_table" / "partition-table.bin")
    gen = Path(__import__("os").environ.get("IDF_PATH", "")) / "components" / \
        "partition_table" / "gen_esp32part.py"
    if not gen.is_file():
        sys.exit("IDF_PATH is not set — run . $IDF_PATH/export.sh first")
    csv_text = subprocess.run([sys.executable, str(gen), str(table)],
                              check=True, capture_output=True, text=True).stdout
    parts = parse_partitions(csv_text)
    slot_off = parts[f"ota_{args.slot}"]

    # boot slot = (seq - 1) % 2, so slot 1 needs an even seq and slot 0 an odd one.
    seq = 2 if args.slot == 1 else 1
    print(f"staging {app.name} ({app.stat().st_size} bytes) into ota_{args.slot} @ {slot_off:#x}, "
          f"otadata seq={seq}, state=NEW")

    esptool(args.port, "write_flash", hex(slot_off), str(app))
    with tempfile.NamedTemporaryFile(suffix=".bin", delete=False) as f:
        f.write(otadata_blob(seq))
        otadata_path = f.name
    esptool(args.port, "write_flash", hex(parts["otadata"]), otadata_path)

    if args.then_reset:
        esptool(args.port, "run", reset_after=True)
    print(f"\nota_{args.slot} is staged as NEW. On the next boot the bootloader promotes it to")
    print("PENDING_VERIFY; watch the serial log for either")
    print("  'image confirmed (healthy and joined) — rollback cancelled'   (the gate accepted it)")
    print("  or a revert to the other slot if it is reset before the gate confirms.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
