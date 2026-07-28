#!/usr/bin/env python3
"""serial_read.py — read-only serial capture from a ZigNode board.

`idf.py monitor` needs a TTY and toggles DTR/RTS, which on the native USB-Serial-JTAG can drop the
chip into DOWNLOAD mode (DTR is strapped to the boot pin). This reader is deliberately passive:
it holds DTR high, never pulses RTS, and just prints whatever arrives — so it is safe to run from
a script or CI and it cannot reset the board out from under you.

    tools/serial_read.py                       # auto-detect the port, read 20 s
    tools/serial_read.py /dev/cu.usbmodem2101 45

SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
"""

import glob
import sys
import time

try:
    import serial  # pyserial — ships in the ESP-IDF python env
except ImportError:
    sys.exit("needs pyserial: use the IDF python env, e.g.\n"
             "  ~/.espressif/python_env/idf*/bin/python tools/serial_read.py")


def find_port() -> str:
    ports = sorted(glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*"))
    if not ports:
        sys.exit("no /dev/cu.usbmodem* or /dev/ttyACM* found — is the board plugged in?")
    return ports[0]


def main() -> int:
    port = sys.argv[1] if len(sys.argv) > 1 else find_port()
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0

    deadline = time.time() + secs
    print(f"--- reading {port} for {secs:g}s (read-only, no reset) ---", flush=True)

    while time.time() < deadline:
        try:
            # dtr=True keeps the boot strap high; rts is left alone on purpose.
            with serial.Serial(port, 115200, timeout=0.3, dsrdtr=False) as s:
                s.dtr = True
                while time.time() < deadline:
                    chunk = s.read(4096)
                    if chunk:
                        sys.stdout.write(chunk.decode("utf-8", "replace"))
                        sys.stdout.flush()
        except (serial.SerialException, OSError):
            # The port re-enumerates across a reboot; wait for it to come back.
            time.sleep(0.4)
    print("\n--- done ---", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
