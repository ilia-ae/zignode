# Plant Pump — Design & Firmware Contract

This document is the design contract for the firmware. As of **v2.0.0** it is a **modular core**
that runs on more than one board — M5Stack NanoH2 (ESP32-H2), Seeed XIAO ESP32-C6, and the XIAO
C6 on the Seeed Expansion Base (OLED / buzzer / RTC / microSD). Two companion docs own the parts
that changed most in v2: **[docs/MODULES.md](MODULES.md)** (the module registry + how a peripheral
plugs in) and **[docs/BOARDS.md](BOARDS.md)** (board selection, the capability matrix, build
channels). This file covers the hardware contract, the safety invariants, and the Zigbee model.
If code and this document disagree, the code wins — please file an issue.

## 0. Architecture (v2)

The core is fixed; peripherals are **modules** compiled in per-board. Each module exports one
`pp_module_t` (`src/private_include/pp_module.h`) and lives in an explicit, ordered, `#if`-guarded
array in `src/pp_registry.c`. `plant_pump.c` no longer names modules by hand — it runs the array in
two bands: a **CORE band** in `plant_pump_init()` (after the pump is parked OFF) and a **RADIO
band** in `plant_pump_start()` (last). One in-process event (`pp_broadcast()`, `pp_event.h`) reaches
every module's `on_event`, so "pump on" drives the LED, the log, the Zigbee report, the OLED and
the buzzer with no orchestration code. Board selection is a Kconfig `choice` (`PLANT_PUMP_BOARD`),
decoupled from the chip target, so two boards can share one chip (bare C6 vs C6+Expansion). See
MODULES.md / BOARDS.md.

## 1. Hardware (verified against schematic `SCH_M5NanoH2_v0.0.3_2025_08_20`)

Board: **M5Stack NanoH2 Dev Kit**, SoC **ESP32-H2FH4S** (RISC-V, 96 MHz, 4 MB
flash, 320 KB SRAM). Radios: **BLE 5 + IEEE 802.15.4** (Zigbee 3.0 / Thread /
Matter-over-Thread). **No Wi-Fi.** Programming/console over **native
USB-Serial-JTAG** (GPIO26/27), no UART bridge.

| Silkscreen | GPIO | ADC | Role in this firmware |
|-----------|------|-----|-----------------------|
| **G1** (Grove white) | GPIO1 | ADC1_CH0 | Transistor/MOSFET gate — **active-HIGH** (HIGH = pump ON). Also moisture ADC in relay mode. |
| **G2** (Grove yellow) | GPIO2 | ADC1_CH1 | Relay `IN` — **active-LOW** (LOW = pump ON). Also moisture ADC in transistor mode. |
| 5V / GND (Grove) | — | — | Sensor / relay module power + ground. |
| G3 | GPIO3 | ADC1_CH2 | On-board **IR LED** (`board_pins.h` `PIN_IR`) — NEC transmit via 0xFC00 attr `0x000A ir_nec`. |
| G4 | GPIO4 | — | On-board **blue LED** (active-HIGH) — activity blink. |
| G9 | GPIO9 | — | **BOOT/user button** (active-LOW, external pull-up). |
| G10 | GPIO10 | — | **WS2812 power-enable** (drive HIGH to power the RGB LED). |
| G11 | GPIO11 | — | **WS2812 data** (single RGB pixel). |

> ESP32-H2 strapping pins: GPIO2, GPIO3, GPIO8, GPIO9, GPIO25. G2=GPIO2 (MTMS)
> is a strapping pin but is only sampled at reset; using it as a runtime output
> for the relay is fine. External resistors (below) keep it safe through reset.

### Required external wiring (safety-critical)

- **Relay path (G2, active-LOW):** external **pull-up 10 kΩ from G2 → 3V3** so the
  relay reads de-energized during the power-on-reset Hi-Z window. Use an
  opto-isolated relay board; drive `IN` from 3V3, power the coil from 5V.
  Mandatory for AC / mains pumps (galvanic isolation).
- **Transistor path (G1, active-HIGH):** **100 Ω** gate series resistor, **10 kΩ**
  gate pull-down (G1 → GND) so the FET is OFF at boot, **flyback diode** across the
  DC pump. Use a true logic-level N-MOSFET (AO3400 / SI2302 / IRLML0030). DC pumps
  only (5/12/24 V) — never switch mains with a bare FET.

### The 2-pin constraint (important)

The Grove port exposes only G1 and G2 as user signals. There are **three pump
modes** (0xFC00 attr `0x0009 pump_mode`), and only the two single-driver modes
leave a Grove pin free for the **soil-moisture sensor**, which reads whichever pin
the active mode does NOT drive:

- **Relay mode (`PUMP_MODE_RELAY = 0`, G2 only):** pump on G2 → moisture ADC reads **G1 (ADC1_CH0)**.
- **Transistor mode (`PUMP_MODE_TRANSISTOR = 1`, G1 only):** pump on G1 → moisture ADC reads **G2 (ADC1_CH1)**.
- **Both mode (`PUMP_MODE_BOTH = 2`, DEFAULT):** G1 **and** G2 are driven together, so **no Grove pin is free** — the moisture sensor is auto-disabled (`moisture_enabled = false`).

`PUMP_MODE_BOTH` is the **default**: it drives the relay and the transistor path in
lock-step, so a pump wired to *either* path runs out of the box without first
picking a mode — at the cost of on-board moisture sensing. Switch to relay-only or
transistor-only to free a Grove pin for the sensor. Do not hot-swap `pump_mode` at
runtime while a moisture sensor is attached to a pin the new mode will drive —
`moisture_on_mode_change()` re-points the ADC and logs a warning / disables the
sensor if it would collide with a pump pin.

## 2. Control invariants (safety first)

1. **Boot-safe OFF before radios.** `pump_control_init()` is the FIRST hardware
   call in `app_main`, before Zigbee/NVS-heavy init. It sets both pins to their
   inactive-safe level (G2=HIGH, G1=LOW) and latches OFF. The pump only ever turns
   on in response to an explicit, currently-valid command.
2. **Single choke-point.** `pump_set(bool)` is the ONLY place that writes G1/G2 to
   drive the load. Mode logic: relay → write G2 (active-low), park G1 LOW;
   transistor → write G1 (active-high), park G2 HIGH; both (default) → drive G2
   (active-low) **and** G1 (active-high) together. On mode change: force both OFF,
   then arm the selected driver(s).
3. **Max-runtime watchdog.** Every ON transition arms a one-shot `esp_timer` for
   `max_runtime_s` (default 300, hard ceiling 3600). On expiry → forced `pump_set(false)`
   regardless of connectivity, and set `PUMP_FLAG_MAXRUN_TRIPPED`. OFF cancels it.
4. **Task Watchdog (TWDT)** enabled: a firmware hang resets the MCU; reset returns
   the pads to Hi-Z, and the external resistors re-park the pump OFF.
5. **Min-off cooldown.** Enforce `min_off_time_s` between a stop and the next start
   (protects motor + relay contacts). A blocked start returns `ESP_ERR_INVALID_STATE`
   and sets `PUMP_FLAG_COOLDOWN`.
6. **Dry-run gate.** `pump_set_run_permitted(false)` (from the moisture module on a
   sensor fault or out-of-range read, when configured fail-safe) blocks starts and
   sets `PUMP_FLAG_DRYRUN_BLOCK`. Sensor fault is treated as "unsafe → do not run".

## 3. Zigbee model (classic `esp_zb_*` API, esp-zigbee-lib 1.6.x)

Role: **Router (ZCZR)** by default (mains-powered). Native 802.15.4 radio.
One `esp_zb_ep_list_t`, three endpoints, one `esp_zb_device_register()`.

| EP | Name | HA device id | Clusters (server unless noted) | Meaning |
|----|------|--------------|--------------------------------|---------|
| **10** | Pump | On/Off Output (0x0009) | Basic, Identify, On/Off, **0xFC00 config (plain custom)**, OTA Upgrade (client) | Main pump on/off. `onTime` supports timed-on. |
| **11** | Auto-water | On/Off Output | Basic-min, On/Off | Master switch for the device's own watering program. **OFF by default** — with it off no rule can ever start the pump. |
| **13** | Soil | (sensor) | Basic-min, Relative Humidity Measurement (0x0405) | Soil moisture 0–100 % (reported as humidity %). |

> **Pump mode is no longer an endpoint.** The former EP12 (Mode on/off) is removed;
> the 3-way driver select is the `0x0009 pump_mode` config attribute below
> (0 = relay, 1 = transistor, 2 = both, **default 2**).

**Custom config cluster `0xFC00`** — a **plain (non-manufacturer-specific) custom
cluster**; its attributes carry **no** manufacturer code, and the Z2M converter must
omit `manufacturerCode` too. (The `0x131B` id is used only for the OTA image, not here.)
Attributes on EP10 (all read/write unless noted). A Zigbee2MQTT external converter
(`docs/zigbee2mqtt/`) exposes these as HA numbers, plus a `pump_mode` enum:

| Attr | Type | Meaning |
|------|------|---------|
| 0x0000 | u16 | `max_runtime_s` (clamped ≤ 3600) |
| 0x0001 | u16 | `min_off_time_s` |
| 0x0002 | u8  | `dry_threshold_pct` — *legacy, storage only since v1.1* (see below) |
| 0x0003 | u8  | `wet_threshold_pct` — *legacy, storage only* |
| 0x0004 | u32 | `auto_interval_s` — *legacy, storage only* |
| 0x0005 | u16 | `auto_duration_s` — *legacy, storage only* |
| 0x0006 | u16 | `moist_raw_air` (dry calibration) |
| 0x0007 | u16 | `moist_raw_water` (wet calibration) |
| 0x0008 | u8  | **read-only** status flags bitmask (see `pump_control.h`) |
| 0x0009 | u8  | `pump_mode` — 0 = relay (G2), 1 = transistor (G1), 2 = both (**default**). Writing calls `pump_set_mode`. |
| 0x000A | u32 | `ir_nec` — write `(address << 16) | command` to transmit one NEC frame on the GPIO3 IR LED. Command-style (not persisted). |
| 0x000B | u16 | **read-only** `evtlog_count` — number of events stored in the ring. |
| 0x000C | u16 | `evtlog_select` — write index `i` (0 = oldest) to select an event; a **cursor** (not persisted). Writing refreshes 0x000B/0x000D/0x000E. |
| 0x000D | u32 | **read-only** `evtlog_entry` — packed selected event = `(type << 24) \| (boot << 16) \| arg`. |
| 0x000E | u32 | **read-only** `evtlog_time` — `uptime_s` of the selected event. |

Since v1.1 the same cluster also carries the **watering engine** (moisture ingest and
diagnostics, `0x0010`–`0x0017`), the **program's global limits** (`0x0020`–`0x0027`) and a
**staged rule editor** (`0x0030`–`0x0042`). Those 39 attributes are documented once, in
[`ZIGBEE.md`](ZIGBEE.md), rather than duplicated here. The legacy `0x0002`–`0x0005` tuning
attributes are kept so an older Home Assistant setup does not break, but the engine reads its
schedule from the rule table — writing them changes nothing that waters.

On/Off writes (EP10/11) land in the single `esp_zb_core_action_handler`,
dispatched by `message->info.dst_endpoint`. EP10→`pp_pump_set`, EP11→`pp_we_set_enabled`.
Custom-cluster writes update settings + persist to NVS — except `pump_mode` (0x0009),
which calls `pump_set_mode`, and `ir_nec` (0x000A), which triggers a one-shot NEC
transmit on the GPIO3 IR LED (command-style, not persisted).
Attribute reporting pushes pump state (EP10 On/Off) and moisture (EP13 humidity).

Time-of-day scheduling is **out of scope for firmware** (no RTC). Firmware does
interval-based auto-watering; wall-clock schedules are done in Home Assistant
(`docs/home-assistant/`).

### Event log (module `event_log.[ch]`)

A bounded, wear-safe **persistent event ring** (`CONFIG_PLANT_PUMP_ENABLE_EVENTLOG`,
default y). Records live in a **dedicated `evtlog` NVS partition** (32 KB, separate
from settings/network storage so logging can never wear those out — see the
partition list below). Capacity is fixed (`CONFIG_PLANT_PUMP_EVENTLOG_CAPACITY`, default
**256** events × **8 bytes** each); the ring **wraps around** (oldest overwritten) so
it **can never fill up**, and flash writes are **debounced** so a burst of events
costs at most one write — a dedicated partition + debouncing means it **can't wear
the flash out**. The full log is **dumped to the serial console at every boot**, and
is readable over Zigbee via a **cursor** on the `0xFC00` config cluster.

Each record holds an event type, a boot counter, `uptime_s`, and a `u16` arg.
Event types: `BOOT` (arg = reset reason), `PUMP_ON`/`PUMP_OFF` (arg = status flags),
`AUTO_START`/`AUTO_STOP`, `MODE_CHANGE` (arg = pump mode), `IR_SENT` (arg = NEC
command), `FACTORY_RESET`, `FAULT` (arg = flags).

**Zigbee cursor readout.** Write an index `i` (0 = oldest) to `0x000C evtlog_select`;
the firmware loads that record and refreshes `0x000B evtlog_count`,
`0x000D evtlog_entry` = `(type << 24) | (boot << 16) | arg`, and `0x000E evtlog_time`
= the event's `uptime_s`. Read those three attributes back to reconstruct the entry
(so Home Assistant / Z2M can page through the ring one event at a time).

**Partitions** (`partitions.csv`): `nvs`, `otadata`, `phy_init`, `ota_0`, `ota_1`,
`zb_storage`, `zb_fct`, and the dedicated **`evtlog`** (data/nvs, 32 KB) for this log.

## 4. Modules (files under `components/plant_pump/src/`)

Everything below is component-private; `include/plant_pump.h` is the whole public API and
`main/app_main.c` is six lines. Headers live in `src/private_include/`. Each module exports a
`pp_module_t`; the core drives them through the registry (§0). See MODULES.md to add one.

| File | Responsibility |
|------|----------------|
| `plant_pump.c` | Prologue (pump parked **before** NVS/radio via the one fatal `pp_pump_control_init`) + two registry loops; arms the pump/engine bridges last. Was `app_main`. |
| `pp_registry.c` / `pp_module.h` / `pp_event.h` | THE ordered module array + `pp_registry_init_all/start_all`, the `pp_broadcast()` event fan-out, and the pump/engine→broadcast bridges. |
| `i2c_bus.c` | One lazily-created shared I2C master (Expansion Base) for the OLED + RTC. |
| `board.c` / `board_pins.h` | Per-board GPIO/ADC map and early init. On the C6 it drives the RF switch and antenna select — without it 802.15.4 is ~30 dB down. |
| `app_config.h` | Compile-time first-boot defaults. |
| `pump_control.c` | `pp_pump_set`, mode, mutual exclusion, max-runtime watchdog, min-off cooldown, dry-run gate, the OTA maintenance lock, status flags. **Every** start goes through here. |
| `moisture.c` | ADC oneshot on whichever Grove pin the active mode does not drive; calibration, %. |
| `watering_program.c` | The rule model: 8 rules × 4 profiles + global limits, validated, CRC'd, versioned NVS blob with a debounced flush. Seeds rule 0 from legacy settings on upgrade — **disabled**. |
| `watering_engine.c` | Evaluates the program on a 5 s tick and drives the pump. Fails **closed** on stale moisture, never stops a run it does not own, persists the daily budget so a reboot cannot refill it. Replaced the old interval scheduler. |
| `status_led.c` | WS2812 state colours (H2) or a single active-low user LED (C6). |
| `button.c` | Short = toggle pump (persistent), double = toggle automation, long (>3 s) = factory reset. |
| `nvs_store.c` | Persist `pump_settings_t`; factory reset. |
| `event_log.c` | Bounded wear-safe persistent event ring in the dedicated `evtlog` partition; serial dump at boot + Zigbee cursor readout (0xFC00 attrs 0x000B–0x000E). |
| `zigbee_device.c` | Stack init, endpoints/clusters, the 0xFC00 surface including the staged rule editor, reporting, OTA client + pump interlock. |
| `ota_guard.c` | Decides whether a freshly installed image keeps running: confirms only once the pump is parked and Zigbee has joined, with a fallback for an offline coordinator. |
| `time_source.c` | The wall clock, from SNTP (C6, Wi-Fi), the Zigbee coordinator's Time cluster (both boards), or the **PCF8563 RTC** (Expansion Base). Precedence SNTP > Zigbee > RTC; probes the coordinator until it answers; with no source, time-of-day rules refuse rather than approximate. |
| `wifi_window.c` | Wi-Fi as a self-closing maintenance window, or permanently on when configured (mDNS `plantpump.local`) — see docs/ZIGBEE.md §0 for what that costs Zigbee. |
| `web_ui.c` / `src/web/index.html` | The device's own control panel over HTTP: status, pump + live timer, the rule editor, the event log, Zigbee/Wi-Fi/coexistence diagnostics, firmware upload. HTML is gzipped + embedded at build time. |
| `ir_blaster.c` | NEC transmit over RMT (M5NanoH2 only; on the C6 that GPIO is the RF switch). |
| `oled.c` | SSD1306 128×64 status screen (Expansion Base): in-tree driver + 5×7 font, repainted on events + a 1 s timer. |
| `beeper.c` | Passive buzzer (Expansion Base): non-blocking LEDC tones on pump start/stop/fault. |
| `rtc.c` | PCF8563 battery-backed clock (Expansion Base): seeds the wall clock at cold boot; a good SNTP/Zigbee time is written back to the coin cell. |
| `sd.c` | microSD pump/telemetry log (Expansion Base, **default off** — SD SPI pins overlap the pump): RAM-buffered, batched fsync, daily files rolled + pruned. |

## 5. LED states (WS2812, single pixel)

boot=white pulse · joining=blue blink · joined-idle=dim green · pumping=solid cyan ·
auto-wait=dim teal · dry-run/blocked=amber · error=red blink · identify=fast white ·
config=magenta. Blue on-board LED = brief activity flash on each Zigbee command.

## 6. Build / flash (see docs/BUILD.md)

esp-idf **v5.4.1+** (v5.4.4; ≥5.4.1 required for H2 v1.2/ECO5). Build a **board** (and optional
release/beta/debug channel) with `tools/build_board.sh <m5nanoh2|xiao_c6|xiao_c6_exp>[:<channel>]`
— each into an isolated `build.<board>/` (see docs/BOARDS.md). Flash over USB-Serial-JTAG:
`idf.py -p <port> flash monitor` (hold the button/boot strap while plugging in for download mode if
needed). OTA via Zigbee or the C6 web upload (dual `ota_0/ota_1` + health-gated rollback).
