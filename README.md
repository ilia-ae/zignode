<!--
SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
-->

<div align="center">

<img src="docs/assets/banner.png" alt="ZigNode — modular ESP32 Zigbee/Wi-Fi node" width="840">

[![CI](https://img.shields.io/github/actions/workflow/status/ilia-ae/zignode/ci.yml?branch=main&style=flat-square&logo=githubactions&logoColor=white&label=CI)](https://github.com/ilia-ae/zignode/actions/workflows/ci.yml)
[![ESP Component Registry](https://components.espressif.com/components/ilia-ae/zignode/badge.svg)](https://components.espressif.com/components/ilia-ae/zignode)
[![firmware](https://img.shields.io/badge/firmware-2.0.0-6e56cf?style=flat-square)](components/zignode/CHANGELOG.md)
[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.4.4-E7352C?style=flat-square&logo=espressif&logoColor=white)](https://docs.espressif.com/projects/esp-idf/en/v5.4.4/)
[![license](https://img.shields.io/badge/license-MIT-yellow?style=flat-square&logo=opensourceinitiative&logoColor=white)](LICENSE)
[![SemVer](https://img.shields.io/badge/SemVer-2.0.0-303030?style=flat-square)](https://semver.org/)
[![PRs welcome](https://img.shields.io/badge/PRs-welcome-brightgreen?style=flat-square)](CONTRIBUTING.md)

[![ESP32-C6](https://img.shields.io/badge/ESP32--C6-supported-E7352C?style=flat-square&logo=espressif&logoColor=white)](#supported-boards)
[![ESP32-H2](https://img.shields.io/badge/ESP32--H2-supported-E7352C?style=flat-square&logo=espressif&logoColor=white)](#supported-boards)
[![RISC-V](https://img.shields.io/badge/RISC--V-32--bit-283272?style=flat-square&logo=riscv&logoColor=white)](#supported-boards)
[![C](https://img.shields.io/badge/C-C11-A8B9CC?style=flat-square&logo=c&logoColor=white)](components/zignode/src)
[![CMake](https://img.shields.io/badge/CMake-build-064F8C?style=flat-square&logo=cmake&logoColor=white)](CMakeLists.txt)

[![Zigbee 3.0](https://img.shields.io/badge/Zigbee-3.0-EB0443?style=flat-square&logo=zigbee&logoColor=white)](docs/ZIGBEE.md)
[![802.15.4](https://img.shields.io/badge/IEEE-802.15.4-0F4C81?style=flat-square)](docs/ZIGBEE.md)
[![Wi-Fi 6](https://img.shields.io/badge/Wi--Fi_6-802.11ax_STA_·_C6-0A84FF?style=flat-square)](#radios--protocols)
[![coexistence](https://img.shields.io/badge/coexistence-Wi--Fi_+_802.15.4-0A84FF?style=flat-square)](#radios--protocols)
[![OTA](https://img.shields.io/badge/OTA-Zigbee_+_Wi--Fi_·_rollback-2ea043?style=flat-square)](docs/OTA.md)
[![mDNS](https://img.shields.io/badge/mDNS-zignode.local-7c3aed?style=flat-square)](#radios--protocols)
[![SNTP](https://img.shields.io/badge/clock-Zigbee_·_SNTP_·_RTC-546e7a?style=flat-square)](#️-three-time-sources)

[![BLE 5.3](https://img.shields.io/badge/BLE_5.3-hardware--ready-9AA0A6?style=flat-square&logo=bluetooth&logoColor=white)](#radios--protocols)
[![Thread](https://img.shields.io/badge/Thread_1.3-hardware--ready-9AA0A6?style=flat-square)](#radios--protocols)
[![Matter](https://img.shields.io/badge/Matter-roadmap-9AA0A6?style=flat-square)](docs/MATTER.md)

[![Home Assistant](https://img.shields.io/badge/Home_Assistant-integrated-41BDF5?style=flat-square&logo=homeassistant&logoColor=white)](docs/home-assistant)
[![Zigbee2MQTT](https://img.shields.io/badge/Zigbee2MQTT-converter-FF6D00?style=flat-square&logo=zigbee2mqtt&logoColor=white)](docs/zigbee2mqtt)
[![host tests](https://img.shields.io/badge/host_tests-passing-2ea043?style=flat-square)](test/host)
[![pre-commit](https://img.shields.io/badge/pre--commit-configured-FAB040?style=flat-square&logo=precommit&logoColor=black)](.pre-commit-config.yaml)
[![signed commits](https://img.shields.io/badge/commits-GPG_signed-0093DD?style=flat-square&logo=gnuprivacyguard&logoColor=white)](https://github.com/ilia-ae/zignode/commits/main)
[![OpenTimestamps](https://img.shields.io/badge/authorship-OpenTimestamps-F7931A?style=flat-square&logo=bitcoin&logoColor=white)](CITATION.cff.ots)
[![Contributor Covenant](https://img.shields.io/badge/Contributor_Covenant-2.1-5e0d73?style=flat-square)](CODE_OF_CONDUCT.md)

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
| <img src="docs/assets/device-icon-h2.png" width="26" valign="middle"> **M5Stack NanoH2** | ESP32-H2 | Zigbee-only, moisture ADC, IR | `tools/build_board.sh m5nanoh2` |
| <img src="docs/assets/device-icon-c6.png" width="26" valign="middle"> **Seeed XIAO ESP32-C6** | ESP32-C6 | + Wi-Fi + web panel + mDNS | `tools/build_board.sh xiao_c6` |
| <img src="docs/assets/device-icon-c6exp.png" width="26" valign="middle"> **XIAO C6 + Expansion Base** | ESP32-C6 | + OLED, buzzer, RTC, microSD log | `tools/build_board.sh xiao_c6_exp` |

Board selection is a Kconfig `choice` (decoupled from the chip), and each board takes an optional
`:release`/`:beta`/`:debug` channel. See **[docs/BOARDS.md](docs/BOARDS.md)** for the capability
matrix + pin maps and **[docs/MODULES.md](docs/MODULES.md)** for how a peripheral module plugs in.

## What else you need

The board alone is not a system — ZigNode is a Zigbee **device**, so it needs a network to join and
something to talk to.

| | Required? | Notes |
|:--|:--|:--|
| **A Zigbee 3.0 coordinator** | **Yes** | Any standard stick — SONOFF ZBDongle-E/P, UZG-01, ConBee II/III, TI CC2652. Developed and tested against a **UZG-01** (zstack). |
| **Zigbee2MQTT** + an **MQTT broker** | **Yes** *(this path)* | Z2M is the supported integration. It needs a broker — **Mosquitto** is the usual choice (the HA "Mosquitto broker" add-on works). Install the external converter from **[docs/zigbee2mqtt/](docs/zigbee2mqtt)**. |
| *or* **Home Assistant ZHA** | *alternative* | ZHA needs **no MQTT broker**, and standard entities (pump on/off, soil humidity) work out of the box — but the `0xFC00` config cluster needs a **ZHA quirk that this project does not ship**, so tuning/rules would be unavailable. **Z2M is recommended.** |
| **Home Assistant** | Optional | Not required to run, but it's where the automations and the ready-made watering blueprint live → **[docs/home-assistant/](docs/home-assistant)**. |
| **Pump + driver electronics** | **Yes** | A DC pump with a logic-level N-MOSFET, **or** a mains pump with an **opto-isolated relay board**, plus a PSU, a flyback diode and the pull-up/pull-down resistors. **Read [Safety](#safety) before wiring.** |
| **Soil moisture sensor** | Optional | An analog capacitive probe on the free Grove pin (H2), or **separate Zigbee soil sensors** bound directly to the node (cluster `0x0408`). |
| **Wi-Fi network** | Optional, C6 only | Only for the web panel / SNTP / Wi-Fi OTA. Zigbee works without it. |
| **ESP-IDF v5.4.1+** | To build | Only if you build from source. **≥5.4.1 is mandatory** on ESP32-H2 v1.2/ECO5 silicon — see [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md). |

## Radios & protocols

The ESP32-C6 is a multi-protocol radio, so it's worth being explicit about **what the silicon can do
versus what this firmware actually implements**:

| Protocol | ESP32-H2<br><sub>M5Stack NanoH2</sub> | ESP32-C6<br><sub>XIAO / XIAO + Base</sub> | Status in ZigNode |
|:--|:--:|:--:|:--|
| **Zigbee 3.0** | ✅ Router (ZCZR) | ✅ End Device (non-sleepy) | **Shipped** — classic `esp_zb_*` API on `esp-zigbee-lib` 1.6.8: BDB steering on a pinned channel, min-join-LQI gate, multi-endpoint model + the `0xFC00` config cluster. |
| **IEEE 802.15.4** | ✅ native radio | ✅ native radio | **Shipped**, owned by the Zigbee stack. Called directly only for RSSI/LQI link telemetry — no raw 802.15.4 networking. |
| **Zigbee OTA** `0x0019` | ✅ client on EP10 | ✅ client on EP10 | **Shipped** — dual-slot images + bootloader rollback behind a health gate. |
| **Wi-Fi 6** — 802.11ax (HE) | — no Wi-Fi silicon | ✅ STA | **Shipped on C6, and measured** — the panel reports `esp_wifi_sta_get_negotiated_phymode()`, and on a Wi-Fi 6 AP it reads **`HE20`**: the link really is running 802.11ax, not merely talking to an AP that could. Falls back to b/g/n otherwise. Station mode comes up *after* Zigbee joins and coexists with 802.15.4: web panel, mDNS, SNTP, ICMP link monitor, HTTP firmware upload. Not done: explicit **iTWT** power-save tuning. No SoftAP, no ESP-NOW, no TLS. |
| **Bluetooth LE 5.3** | ⚪ hardware-ready | ⚪ hardware-ready | **Not implemented** — the controller is compiled out of both shipped builds. |
| **Thread 1.3** | ⚪ hardware-ready | ⚪ hardware-ready | **Not implemented** — the single 802.15.4 PHY is exclusively owned by Zigbee, so Thread is mutually exclusive with it. |
| **Matter** | ⚪ over Thread | ⚪ over Wi-Fi or Thread | **Roadmap only** — [docs/MATTER.md](docs/MATTER.md) describes a *separate* `esp-matter` binary; nothing Matter is in the default build. |

<sub>✅ shipped in this firmware · ⚪ hardware-ready — the silicon supports it, ZigNode does not implement it · — not present in the silicon</sub>

## Hardware — reference board (M5Stack NanoH2)

> Pin maps for **all three boards** — including the XIAO C6 and the Expansion Base peripherals —
> are in **[docs/BOARDS.md](docs/BOARDS.md)**. The table below is the original H2 reference wiring.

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

### 💧 Pump & safety

- **Three drive modes, switchable at runtime** — *transistor* (DC via a logic-level N-MOSFET,
  active-HIGH), *relay* (AC/mains via an opto-isolated relay, active-LOW), or **both** (the
  default — a pump wired to either path just works). A single-driver mode frees the other pin
  for the on-board moisture sensor.
- **A safety chain that does not depend on the network.** The pump is **parked OFF before the
  radios start**; every ON goes through one choke-point that arms a **hard max-runtime
  watchdog** (default 300 s, ceiling 3600 s), enforces a **min-off cooldown**, and applies a
  **fail-closed dry-run gate** (stale/faulty moisture ⇒ "unsafe, do not run"). A firmware hang
  trips the Task Watchdog and the pads return to a safe state.
- **Manual dose** — a one-shot "run N seconds" from the panel or Home Assistant that bypasses
  the automation cooldown but never the safety limits.

### 🗓️ Watering rule engine

- **8 independent rules**, each with a trigger — *time of day* (with day-of-week mask and a
  catch-up window), *every N minutes*, *moisture below X*, or *on demand* — and an action:
  a single **pulse**, or a **soak loop** (pulse → wait → re-check, capped by max pulses).
- **Budgets and interlocks:** per-rule minimum gap, a **global daily seconds budget**, a max
  runs-per-day, and a moisture-staleness limit. The engine is **fail-CLOSED** — if it can't
  prove watering is safe and due, it doesn't water.
- **14 human-readable veto reasons** ("soil is not dry enough", "moisture reading is stale",
  "daily budget spent", …) so an idle pump is never a mystery.
- Rules are editable **both** over Zigbee (cursor + commit attributes) **and** in the web panel.

### 📡 Zigbee 3.0

- **Native Zigbee** for **Home Assistant** and **Zigbee2MQTT** — endpoints for Pump (EP10),
  Auto-water (EP11) and Soil moisture (EP13), plus the `0xFC00` config cluster surfaced as HA
  numbers and a `pump_mode` enum.
- **Direct sensor binding** — bind an external Zigbee soil sensor (cluster `0x0408`) straight
  to the node, so auto-watering keeps working even if the coordinator is down.
- **Link telemetry** — parent address, LQI/RSSI, parent poll interval, round-trip time to the
  coordinator, and "last seen by coordinator", all readable live.

### 🛜 Wi-Fi & the web panel &nbsp;<sub>(ESP32-C6)</sub>

The C6 is a **Wi-Fi 6 (802.11ax)** part and the station uses it — associating in 11ax with a Wi-Fi 6
AP, falling back to b/g/n otherwise, and reporting the negotiated PHY in the panel. Wi-Fi comes up
*after* Zigbee joins, and the two share one radio (see the coexistence readout below).

A self-hosted panel at **`http://zignode.local/`** (mDNS), open as a **self-closing maintenance
window** by default or permanently on, with optional HTTP Basic auth — **12 REST endpoints**
across **7 sections**:

- **Live pump card** — animated running state with an elapsed/remaining countdown, plus ON /
  OFF / timed-dose controls.
- **Watering engine** — automation toggle, engine state, the current veto reason, soil moisture
  with reading age, seconds used today, lifetime pumping time and estimated Wh.
- **Rule editor** — all 8 rules, every field, day-of-week pickers, and "run this rule now".
- **Diagnostics** — CPU load, chip temperature, heap (free / minimum-ever / largest block),
  uptime, decoded reset reason, and the event log.
- **Radio coexistence readout** — Wi-Fi and Zigbee share one 2.4 GHz radio; the panel shows the
  effective time-share (ED poll interval) and flags *sharing OK* vs *contended*.
- **Network** — SSID, BSSID, channel/PHY, RSSI, clickable IP / gateway / mDNS links, link
  uptime, connect/drop counters, and a **gateway ping with min/avg/max and loss %**.
- **Antenna switch** — flip between the on-board ceramic antenna and the external **u.FL**
  connector from the browser.

### 🔄 Firmware updates — two independent paths

- **Zigbee OTA** — dual-slot (`ota_0`/`ota_1`) updates from the coordinator.
- **Wi-Fi OTA** — drop a `.bin` into the panel; it is **streamed straight into the inactive
  slot with the pump locked for the duration** of the flash, then the boot partition is switched.
- **Integrity-checked** — the panel hashes the `.bin` in the browser and declares it via
  `X-SHA-256`; the device hashes every byte it accepts and **aborts before the image can become
  bootable** on any mismatch. `GET /api/status` reports the running image's **ELF SHA-256**, so you
  can confirm exactly which build is executing — a version string can't tell two "2.0.0"s apart.
- **Health-gated rollback** — a new image must prove itself or the bootloader **rolls back** to
  the previous one, so a bad update can't leave a pump controller bricked.

### ⏱️ Three time sources

ZCL **Time from the Zigbee coordinator**, **SNTP** over Wi-Fi, and a battery-backed **PCF8563
RTC** that seeds the clock at cold boot. Time-of-day rules simply refuse to run without a clock.
The panel shows the active source, UTC offset, last sync and last correction.

### 🖥️ Expansion peripherals &nbsp;<sub>(XIAO C6 + Expansion Base)</sub>

**SSD1306 OLED** status screen · **passive buzzer** · **PCF8563 RTC** · **microSD event log**
that is **RAM-buffered, batched and rotated** so it never wears out internal flash (off by
default — its SPI pins overlap the pump pads; relocate them via Kconfig to enable).

### 📋 Diagnostics & local control

- **Persistent event log** — a wear-safe ring (boot/reset cause, pump on/off, auto-water cycles,
  mode changes, IR sends, factory reset, faults, OTA) in a dedicated `evtlog` flash partition.
  It is **dumped to the serial console at every boot**, readable over Zigbee (`0xFC00` cursor
  attrs `0x000B`–`0x000E`), and rendered in the panel.
- **Button gestures** — short = toggle pump, double = toggle automation, long ≥3 s = factory
  reset / network leave — plus a status LED (WS2812 on H2, single LED on C6).
- **IR NEC transmitter** <sub>(H2)</sub> — write `(address << 16) | command` to the `0x000A`
  attribute to blast a frame straight from a Home Assistant automation.

### 🧩 Modular by design

Every feature above is a **module** in one explicit, ordered registry with an event bus. Adding a
peripheral is *a file + a descriptor + one gated line* — never an edit to the core. Board
selection is a Kconfig `choice`, decoupled from the chip target. See
**[docs/MODULES.md](docs/MODULES.md)**.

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

ESP-IDF **v5.4.1+** (pinned: v5.4.4). Build a **board profile** — it picks the chip target for
you and builds into its own isolated directory:

```sh
tools/build_board.sh m5nanoh2              # or: xiao_c6 · xiao_c6_exp
tools/build_board.sh xiao_c6_exp:release   # optional :release · :beta · :debug channel
tools/build_board.sh all                   # every board, sequentially
idf.py -B build.xiao_c6_exp -p <PORT> flash monitor
```

> **Don't run `idf.py set-target` in the working tree** — it regenerates `sdkconfig` and wipes
> your Wi-Fi credentials. `build_board.sh` exists precisely to avoid that; see
> [docs/BOARDS.md](docs/BOARDS.md).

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
