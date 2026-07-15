<!--
SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
-->

# M5NanoH2 Plant Pump — Build & Flash

ESP-IDF **v5.4**, target **esp32h2** (RISC-V). Classic `esp_zb_*` Zigbee API
(`esp-zigbee-lib` 1.6.x). Console + flashing go over the board's **native
USB-Serial-JTAG** — there is no UART bridge chip on the NanoH2.

---

## 1. Prerequisites — get the esp32h2 (RISC-V) toolchain

You need ESP-IDF **v5.4** *and* the RISC-V (`riscv32-esp-elf`) toolchain that the
H2 uses. A stock IDF checkout only installs toolchains for the targets you asked
for — **this machine currently has only the `esp32s3` (Xtensa) target installed**,
so the RISC-V toolchain is missing and you must run `install.sh esp32h2` before
anything will build.

```bash
# Clone ESP-IDF v5.4 (skip if you already have it — just check the branch/tag)
git clone -b v5.4 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
cd ~/esp/esp-idf

# Install the esp32h2 toolchain (this is the step that is missing locally).
# Use `all` if you also want to keep esp32s3 etc.; `esp32h2` alone is enough here.
./install.sh esp32h2
```

`install.sh esp32h2` fetches `riscv32-esp-elf`, the OpenOCD build, and the Python
venv. It does **not** disturb any Xtensa toolchains already installed.

### Load the environment (`get_idf`)

Every new shell needs the IDF env exported. The usual alias is `get_idf`:

```bash
# One-time: add the alias to your shell rc
alias get_idf='. $HOME/esp/esp-idf/export.sh'

# Each session, from anywhere:
get_idf
```

After `get_idf`, `idf.py --version` should report `v5.4` and `idf.py` is on `$PATH`.

---

## 2. Set target & build

Run these from the repo root (`m5nanoh2-plant-pump/`):

```bash
get_idf                         # if not already sourced in this shell
idf.py set-target esp32h2       # writes sdkconfig from sdkconfig.defaults; do this ONCE
idf.py build
```

`set-target esp32h2` reads `sdkconfig.defaults` (which pins the H2 target, the
custom `partitions.csv`, the classic Zigbee stack `CONFIG_ZB_ZCZR=y`, native-radio,
USB-Serial-JTAG console, watchdogs, and app-rollback). It also pulls the managed
components declared in `main/idf_component.yml` (`esp-zigbee-lib`/`esp-zboss-lib`
`~1.6.7` and `led_strip ^3.0.0`) into `managed_components/`.

> Re-run `idf.py set-target esp32h2` only if you nuke `sdkconfig`. For normal edits
> use `menuconfig` (below) — `set-target` resets your config back to the defaults.

---

## 3. Flash & monitor over native USB-Serial-JTAG

> **Chip revision (ESP32-H2 v1.x / ECO5):** `sdkconfig.defaults` sets
> `CONFIG_ESP32H2_REV100_DEVELOPMENT=y` so the image accepts **v1.x** silicon (this
> dev-kit reports **v1.2**). Without it, `idf.py flash` fails with *"requires chip revision
> in range [v0.0 - v0.99]"*, and if force-flashed the bootloader refuses the app at
> runtime (*"No bootable app partitions"* → reboot loop, board stays dark). It is already
> enabled in this repo — do not remove it for v1.x boards.

Plug the NanoH2 into USB. On **macOS** it enumerates as `/dev/cu.usbmodem*`
(on Linux `/dev/ttyACM*`). Then:

```bash
idf.py -p /dev/cu.usbmodem<XXXX> flash monitor
```

Convenience wrappers in the repo root auto-detect the port when only one board is
plugged in (chmod once, then just run them):

```bash
chmod +x flash.sh monitor.sh
./flash.sh                       # = idf.py -p <auto> flash monitor
./flash.sh /dev/cu.usbmodem1101  # or pass the port explicitly
./monitor.sh                     # monitor only, no flash
```

Exit the monitor with **Ctrl-]**.

### Download mode (if `flash` can't sync)

The native USB-Serial-JTAG normally auto-resets into the ROM downloader, so plain
`flash` works while the app is running. If a wedged app or a bad image blocks that,
force the ROM bootloader manually:

1. **Unplug** USB.
2. **Hold the G9 button** (GPIO9 = BOOT/user button, active-LOW).
3. **Plug USB back in** while still holding G9, then release.

The chip now sits in download mode; re-run `idf.py -p <port> flash`.

---

## 4. `idf.py menuconfig` — project options

```bash
idf.py menuconfig
```

### Plant Pump (M5NanoH2) menu

Top-level menu **"Plant Pump (M5NanoH2)"** (`main/Kconfig.projbuild`), all default-on
except IR:

| Option | Default | Effect |
|---|---|---|
| `PUMP_ENABLE_MOISTURE` | y | Soil-moisture ADC on the free Grove pin. Turn off if both actuators are wired (no free pin) or no sensor. |
| `PUMP_ENABLE_SCHEDULER` | y | Interval-based auto-watering (moisture-gated). Time-of-day is delegated to Home Assistant. |
| `PUMP_ENABLE_ZB_CONFIG_CLUSTER` | y | Exposes custom cluster **0xFC00** so max-runtime / thresholds / calibration / interval are writable from Z2M/HA (needs the converter in `docs/zigbee2mqtt/`). |
| `PUMP_ENABLE_OTA` | y | Adds the ZCL OTA Upgrade **client** cluster on EP10. Needs the dual-slot table + an OTA image server (see `docs/OTA.md`). |
| `PUMP_ENABLE_IR` | n | Init the on-board IR LED (GPIO3). Off by default; **conflicts with moisture ADC** (GPIO3 = ADC1_CH2). |
| `PUMP_IDENTIFY_USES_RGB` | y | Use the WS2812 for Zigbee Identify. |

### Zigbee role — Router (ZCZR) vs. End Device (ZED)

Default build is a **mains-powered Router (ZCZR)** — `sdkconfig.defaults` sets
`CONFIG_ZB_ZCZR=y`. To build a **sleepy End Device** instead (battery use), switch
the role under **Component config → Zigbee → Zigbee device role** (set
`CONFIG_ZB_ZED=y`, and the ZCZR option turns off). Equivalent by hand:

```
# ZCZR (default, this repo):
CONFIG_ZB_ZCZR=y
# ZED (battery / sleepy):
# CONFIG_ZB_ZED=y      # and remove CONFIG_ZB_ZCZR=y
```

The role is baked into the image at build time. Changing it is a re-flash, and the
device must re-join (see erase-flash below).

---

## 5. Erase flash before the first Zigbee join

The Zigbee stack keeps network state (keys, PAN, bindings) in the `zb_storage` NVS
partition. On a **fresh board**, after **changing the Zigbee role**, or when a join
misbehaves, wipe everything so the device starts commissioning clean:

```bash
idf.py -p /dev/cu.usbmodem<XXXX> erase-flash
idf.py -p /dev/cu.usbmodem<XXXX> flash monitor
```

`erase-flash` clears the whole flash (app + all NVS). After it, the device boots
into steering/join and the LED goes to the "joining" blue blink (DESIGN §5). A
long-press on G9 (>3 s) does an in-field factory reset (network leave + `zb_storage`
erase + reboot) without a cable — see `zigbee_factory_reset()`.

> Safety note (DESIGN §2): `pump_control_init()` runs *before* the radios and parks
> both pins inactive-safe (G2=HIGH, G1=LOW), so an erase/re-flash cycle never leaves
> the pump energized. The external pull-up/pull-down resistors keep it OFF through
> the reset Hi-Z window.

---

## 6. Common gotchas

- **`idf.py: command not found`** → you didn't `get_idf` in this shell.
- **`riscv32-esp-elf ... not found` / wrong toolchain** → you skipped
  `./install.sh esp32h2` (see §1). This is the expected failure on this machine.
- **`flash` hangs on "Connecting…"** → force download mode with G9 (§3).
- **Wrong `/dev/cu.*`** → macOS also shows a `/dev/cu.usbmodem*Bluetooth*` and
  paired-phone modems; pick the one that appears/disappears as you replug the board,
  or pass it explicitly to `flash.sh`.
