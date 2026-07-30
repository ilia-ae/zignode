#!/usr/bin/env python3
"""serial_read.py — read-only serial capture from a ZigNode board.

`idf.py monitor` needs a TTY and toggles DTR/RTS, which on the native USB-Serial-JTAG can drop the
chip into DOWNLOAD mode (DTR is strapped to the boot pin). This reader is deliberately passive:
it holds DTR high, never pulses RTS, and just prints whatever arrives — so it is safe to run from
a script or CI and it cannot reset the board out from under you.

    tools/serial_read.py                       # auto-detect the port, read 20 s
    tools/serial_read.py /dev/cu.usbmodem2101 45
    tools/serial_read.py /dev/cu.usbmodem2101 45 --reset   # reboot first, to capture the boot log

`--reset` is opt-in for exactly the reason above: it drives the same lines that can strand the chip
in DOWNLOAD mode, so it uses esptool's USB-JTAG-Serial sequence, which passes through the pin states
in the order that leaves IO0 high (run mode) rather than low (download mode).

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


def reset(port: str) -> None:
    """Reboot into the APPLICATION, not the ROM downloader.

    Delegated to esptool rather than driving DTR/RTS here. On the C6's native USB-Serial-JTAG those
    lines map to IO0/EN and the ORDER of the intermediate states decides whether the chip comes up
    running or sits mute in download mode — hand-rolling that sequence was tried, and it stranded
    the board. esptool already owns the per-chip variants of this dance; --after hard_reset ends
    with the chip running the app.
    """
    import subprocess
    subprocess.run([sys.executable, "-m", "esptool", "-p", port, "--after", "hard_reset",
                    "flash_id"], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.1)


def main() -> int:
    argv = [a for a in sys.argv[1:] if a != "--reset"]
    do_reset = "--reset" in sys.argv

    port = argv[0] if len(argv) > 0 else find_port()
    secs = float(argv[1]) if len(argv) > 1 else 20.0

    if do_reset:
        try:
            reset(port)
        except (serial.SerialException, OSError) as e:
            print(f"--- reset failed ({e}); capturing anyway ---", flush=True)

    deadline = time.time() + secs
    print(f"--- reading {port} for {secs:g}s "
          f"({'reset first' if do_reset else 'read-only, no reset'}) ---", flush=True)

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
