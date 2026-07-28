<!--
SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
-->

<div align="center">

<img src="docs/assets/banner.svg" alt="ZigNode — modular ESP32 Zigbee/Wi-Fi node" width="840">

[![CI](https://github.com/ilia-ae/zignode/actions/workflows/ci.yml/badge.svg)](https://github.com/ilia-ae/zignode/actions/workflows/ci.yml)
[![ESP Component Registry](https://components.espressif.com/components/ilia-ae/zignode/badge.svg)](https://components.espressif.com/components/ilia-ae/zignode)
[![firmware 2.0.0](https://img.shields.io/badge/firmware-2.0.0-6e56cf)](CHANGELOG.md)
[![ESP-IDF v5.4.4](https://img.shields.io/badge/ESP--IDF-v5.4.4-E7352C?logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.4.4/)
[![ESP32 H2 | C6](https://img.shields.io/badge/ESP32-H2%20%7C%20C6-15161A?logo=espressif&logoColor=white)](#supported-boards)
[![Zigbee 3.0](https://img.shields.io/badge/Zigbee-3.0-EB1C24)](docs/ZIGBEE.md)
[![Home Assistant](https://img.shields.io/badge/Home%20Assistant-integrated-41BDF5?logo=homeassistant&logoColor=white)](docs/home-assistant)
[![Zigbee2MQTT](https://img.shields.io/badge/Zigbee2MQTT-converter-FF6D00)](docs/zigbee2mqtt)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![PRs welcome](https://img.shields.io/badge/PRs-welcome-brightgreen)](CONTRIBUTING.md)

<strong>A modular ESP32 Zigbee/Wi-Fi node — safety-first firmware you extend with modules.</strong><br>
Its flagship module drives a DC pump (MOSFET) or a mains pump (opto-relay) and auto-waters from a
programmable rule engine — controllable from <b>Home Assistant</b> / <b>Zigbee2MQTT</b>.
The pump is just one module; the core runs on multiple boards, peripherals compiled in per board.

</div>

---

## ✨ Highlights

|  |  |  |
|:--|:--|:--|
| 🧩 **Modular core** | 💧 **Safety-first pump** | 📡 **Native Zigbee 3.0** |
| Module registry + event bus — add a peripheral in one file, no core edit. | Parked OFF before radios, hard max-runtime watchdog, dry-run gate, min-off cooldown. | Router for Home Assistant & Zigbee2MQTT: pump / auto-water / soil endpoints + `0xFC00` config. |
| 🛜 **Wi-Fi web panel** | 🖥️ **Expansion peripherals** | 🔄 **OTA + rollback** |
| C6 only: live panel at `zignode.local` — telemetry + a local update window. | OLED · buzzer · PCF8563 RTC · wear-safe microSD event log (RAM-buffered). | Dual-slot Zigbee / HTTP OTA, health-gated with bootloader rollback. |

> Built with ESP-IDF **v5.4.4** (**≥5.4.1 required** for the ESP32-H2 v1.2/ECO5 silicon — see
> [docs/BUILD.md](docs/BUILD.md)) and the classic `esp-zigbee-lib` 1.6.x (`esp_zb_*`) API.

## Supported boards

| Board | Chip | Extras | Build |
|:--|:--|:--|:--|
| <img src="docs/assets/device-icon.png" width="22" valign="middle"> **M5Stack NanoH2** | ESP32-H2 | Zigbee-only, moisture ADC, IR | `tools/build_board.sh m5nanoh2` |
| <img src="docs/assets/device-icon-c6.png" width="22" valign="middle"> **Seeed XIAO ESP32-C6** | ESP32-C6 | + Wi-Fi + web panel + mDNS | `tools/build_board.sh xiao_c6` |
| <img src="docs/assets/device-icon-c6.png" width="22" valign="middle"> **XIAO C6 + Expansion Base** | ESP32-C6 | + OLED, buzzer, RTC, microSD log | `tools/build_board.sh xiao_c6_exp` |

Board selection is a Kconfig `choice` (decoupled from the chip), and each board takes an optional
`:release`/`:beta`/`:debug` channel. See **[docs/BOARDS.md](docs/BOARDS.md)** for the capability
matrix + pin maps and **[docs/MODULES.md](docs/MODULES.md)** for how a peripheral module plugs in.

## Hardware

Board: **M5Stack NanoH2 Dev Kit** · SoC **ESP32-H2FH4S** (RISC-V, 96 MHz, 4 MB flash,
320 KB SRAM). Radios: **BLE 5 + IEEE 802.15.4** (Zigbee 3.0 / Thread / Matter-over-Thread).
**No Wi-Fi.** Programming and console are over the SoC's **native USB-Serial-JTAG** (no UART
bridge). Pin map verified against schematic `SCH_M5NanoH2_v0.0.3_2025_08_20`.

| Silkscreen | GPIO | Role in this firmware |
|-----------|------|-----------------------|
| **G1** (Grove white)  | GPIO1  | **Transistor/MOSFET gate — active-HIGH** (HIGH = pump ON). Moisture ADC (ADC1_CH0) when in relay mode. |
| **G2** (Grove yellow) | GPIO2  | **Relay `IN` — active-LOW** (LOW = pump ON). Moisture ADC (ADC1_CH1) when in transistor mode. |
| 5V / GND (Grove)      | —      | Sensor / relay-module power + ground. |
| G3  | GPIO3  | On-board **IR LED** (`PIN_IR`) — NEC transmit, drivable from HA via `ir_nec`. |
| G4  | GPIO4  | On-board **blue LED** (active-HIGH) — per-command activity blink. |
| G9  | GPIO9  | **BOOT / user button** (active-LOW, external pull-up). |
| G10 | GPIO10 | **WS2812 power-enable** — drive HIGH to power the RGB pixel. |
| G11 | GPIO11 | **WS2812 data** (single RGB pixel). |

> G2 = GPIO2 (MTMS) is a strapping pin, but it is only sampled at reset; using it as a
> runtime relay output is fine. The external resistors below keep it safe through the
> power-on-reset window.

## Features

- **Three pump-drive modes, selectable over Zigbee** — *transistor* (DC via a logic-level
  N-MOSFET on G1, active-HIGH), *relay* (AC/mains via an opto-isolated relay on G2,
  active-LOW), or *both* (drive G1 **and** G2 together). **Both is the default**, so a pump
  wired to either path just works out of the box; either single-driver mode instead frees
  the other Grove pin for the moisture sensor.
- **Native Zigbee** to **Home Assistant** and **Zigbee2MQTT** — Router (ZCZR) role, three
  endpoints: Pump (EP10), Auto-water (EP11), Soil moisture (EP13), plus a config cluster
  `0xFC00` exposed as HA numbers and a `pump_mode` enum. (Pump mode is the `0x0009` config
  attribute now, not a separate endpoint.)
- **Interval auto-watering with moisture gating** — runs on a configurable interval, starts
  below `dry_threshold_pct`, stops above `wet_threshold_pct` (hysteresis). Time-of-day
  schedules are delegated to Home Assistant (the board has no RTC).
- **Capacitive soil-moisture sensing** on the free Grove pin, with air/water calibration and
  a fail-safe dry-run gate (sensor fault ⇒ treated as "unsafe, do not run").
- **Max-runtime safety watchdog** — every ON arms a one-shot timer (default 300 s, hard
  ceiling 3600 s); on expiry the pump is force-stopped regardless of connectivity. Plus a
  min-off cooldown to protect the motor and relay contacts.
- **Local control** — button (short = toggle pump on/off, double = toggle auto-water, long ≥3 s =
  factory reset / network leave) and a WS2812 status LED with per-state colors.
- **IR NEC transmitter** — the on-board IR LED (GPIO3) sends NEC remote codes on demand.
  Write `(address << 16) | command` to the `0x000A` config attribute (surfaced as an
  `ir_nec` number in Home Assistant) to blast a frame — e.g. drive an appliance straight
  from an HA automation.
- **Persistent event log** — a bounded, wear-safe event ring (boot/reset cause, pump
  on/off, auto-water cycles, mode changes, IR sends, factory reset, faults) in a dedicated
  `evtlog` flash partition. Wraparound means it never fills up and a dedicated partition +
  debounced writes mean it never wears the flash out. The full log is **dumped to the serial
  console at every boot** and is readable over Zigbee (config cluster `0xFC00`, cursor attrs
  `0x000B`–`0x000E`).
- **Zigbee OTA** — dual-slot (`ota_0`/`ota_1`) over-the-air firmware updates.

### The 2-pin moisture constraint

The Grove port only exposes **G1 and G2** as user signals. In the two single-driver modes
the moisture sensor uses whichever Grove pin the active mode does *not* drive: relay mode
pumps on G2 and reads moisture on **G1 (ADC1_CH0)**; transistor mode pumps on G1 and reads
moisture on **G2 (ADC1_CH1)**. The default **both** mode drives *both* pins, so no pin is
free and the moisture sensor is auto-disabled — pick a single-driver mode if you want
on-board moisture sensing. Do not hot-swap `pump_mode` at runtime with a sensor connected to
a pin the new mode will drive; the firmware re-points the ADC and disables the sensor rather
than collide with the pump pin.

## Quick start

ESP-IDF **v5.4.1+** (v5.4.4), target **esp32h2**:

```sh
idf.py set-target esp32h2
idf.py build
idf.py -p <PORT> flash monitor
```

The managed Zigbee/LED components (`esp-zigbee-lib` ~1.6.0, `esp-zboss-lib` ~1.6.0,
`led_strip` ^2.5.0) are pulled automatically at build time. If the board doesn't enumerate
for flashing, hold the button (GPIO9) while plugging in USB to enter download mode.

Full build/flash/OTA details: **[docs/BUILD.md](docs/BUILD.md)**.

## Pairing / Home Assistant

Put a Zigbee coordinator into join mode, then trigger commissioning on the device (fresh
flash auto-joins; otherwise long-press the button to factory-reset and re-join). The three
endpoints surface as switches and a humidity sensor; the `0xFC00` config attributes
(`max_runtime_s`, thresholds, calibration, `pump_mode`, `ir_nec`, …) surface as numbers plus
a `pump_mode` enum.

- **Zigbee2MQTT:** drop in the external converter at **`docs/zigbee2mqtt/zignode.js`**.
- **Home Assistant:** entity map and the auto-water blueprint live under **`docs/home-assistant/`**.
- Endpoint / cluster / attribute reference and the pairing walkthrough: **[docs/ZIGBEE.md](docs/ZIGBEE.md)**.

## Safety

**Read this before wiring a real pump.**

- **Mains through the relay path only.** Switch AC/mains loads exclusively with an
  **opto-isolated relay board** on G2 (drive `IN` from 3V3, power the coil from 5V). Never
  switch mains with a bare MOSFET. DC pumps (5/12/24 V) go on the transistor path.
- **Boot-safe OFF is enforced, but external resistors are mandatory.** Add a **10 kΩ pull-up
  from G2 → 3V3** (relay reads de-energized during the reset Hi-Z window) and, for the
  transistor path, a **100 Ω gate series resistor + 10 kΩ gate pull-down (G1 → GND)** so the
  FET is OFF at boot. Without these, the pump can twitch on during reset.
- **Flyback diode** across any DC pump/motor (cathode to +V). Use a true logic-level N-MOSFET
  (AO3400 / SI2302 / IRLML0030).
- **The firmware defends you in software too:** pump parked OFF before radios init, a single
  `pump_set()` choke-point, a hard max-runtime cutoff, min-off cooldown, a dry-run gate, and
  a Task Watchdog that resets the MCU (returning the pads to Hi-Z) on a hang. None of this
  replaces the resistors and the flyback diode.

See **[docs/DESIGN.md](docs/DESIGN.md)** §1–2 for the full wiring and control-invariant spec.

## Repo layout

```
zignode/
├── CMakeLists.txt              project cmake (project zignode)
├── partitions.csv             dual-OTA (ota_0/ota_1) + zb_storage/zb_fct + evtlog layout
├── sdkconfig.defaults         Zigbee ZCZR defaults, 4 MB flash, OTA rollback ON
├── main/
│   └── app_main.c             six lines: zignode_run(&cfg) — all logic is in the component
├── components/zignode/     THE reusable component (esp32h2 + esp32c6)
│   ├── include/zignode.h   the entire public API surface
│   ├── Kconfig                CONFIG_ZIGNODE_* feature gates, target-aware defaults
│   ├── idf_component.yml      registry metadata + pinned deps (esp-zigbee-lib, led_strip)
│   ├── examples/              minimal app that consumes the component
│   └── src/
│       ├── zignode.c       boot-safe init order, wires the modules together
│       ├── board.c            per-board early init (C6: RF switch + antenna — load-bearing)
│       ├── pump_control.c     THE choke-point: mode, max-runtime, min-off, dry-run, OTA lock
│       ├── watering_program.c rules/profiles/limits model, versioned CRC'd NVS blob
│       ├── watering_engine.c  evaluates the program and drives the pump — fail-CLOSED
│       ├── moisture.c         ADC oneshot on the free Grove pin, calibration, %
│       ├── status_led.c       WS2812 (H2) or single active-low LED (C6)
│       ├── button.c           short=toggle pump · double=automation · long=factory reset
│       ├── nvs_store.c        persist pump_settings_t; factory reset
│       ├── event_log.c        wear-safe persistent event ring (evtlog partition)
│       ├── zigbee_device.c    endpoints, 0xFC00 (incl. rule editor), reporting, OTA client
│       ├── ota_guard.c        health gate: confirms a new image, or lets it roll back
│       ├── ir_blaster.c       NEC transmit over RMT (H2 only)
│       └── private_include/   everything that is not the public API
├── tools/make_ota.py          wraps a build into a ZCL OTA image for a LOCAL index
└── docs/
    ├── DESIGN.md              single source of truth (hardware + firmware contract)
    ├── ZIGBEE.md              endpoints, clusters, every 0xFC00 attribute
    ├── OTA.md                 private updates: rollback, health gate, pump interlock
    ├── BUILD.md               build / flash
    ├── WIRING.md              pump wiring, sensor, external passives
    ├── TROUBLESHOOTING.md     what actually blocked the join (ECO5 + IDF < 5.4.1)
    ├── REUSE.md               reuse map: what we copy vs. clean-room reimplement
    ├── zigbee2mqtt/           Z2M external converter + OTA index template
    └── home-assistant/        on-device program package + HA-driven blueprint
```

## Reuse & licensing

This firmware is built on **permissively licensed Espressif examples** (esp-zigbee-sdk and
esp-idf peripheral examples — mostly CC0-1.0 / Unlicense, ADC and managed components
Apache-2.0), version-matched to the pinned `esp-zigbee-lib` 1.6.x. Board pin *facts* are
ported from M5Stack's MIT-licensed docs. The domain architecture (multi-endpoint model,
safety watchdog, moisture control loop) is **clean-room reimplemented**: GPL-3.0 and
unlicensed community projects were consulted as **design references only, never copied** —
copying them would force this firmware to their license.

Every file copied verbatim keeps its original upstream `SPDX-License-Identifier` header.
Apache-2.0 origins are listed in **[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)**. The
full copy-vs-write decision table is in **[docs/REUSE.md](docs/REUSE.md)**.

## License

**MIT** © 2026 Ilia Arestov. See **[LICENSE](LICENSE)**. Third-party components pulled at
build time (Espressif ESP-IDF, esp-zigbee-sdk / esp-zboss-lib) remain under their own
licenses; see [COPYRIGHT](COPYRIGHT) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
