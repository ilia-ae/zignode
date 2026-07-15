<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Ilia Arestov -->

# Changelog

All notable changes to this project are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added
- **Persistent event log** — new `event_log.[ch]` module: a bounded (default 256 events ×
  8 bytes), wear-safe event ring in a **dedicated `evtlog` NVS partition** (32 KB, added to
  `partitions.csv`). Wraparound (oldest overwritten) means it never fills up; debounced
  writes + the dedicated partition mean it never wears the flash out. Records `BOOT` (reset
  reason), `PUMP_ON`/`PUMP_OFF` (status flags), `AUTO_START`/`AUTO_STOP`, `MODE_CHANGE`,
  `IR_SENT` (NEC command), `FACTORY_RESET`, and `FAULT` (flags). The full log is **dumped to
  the serial console at every boot** and is **readable over Zigbee** via a cursor on the
  `0xFC00` config cluster: `0x000B evtlog_count` (u16, R/O), `0x000C evtlog_select` (u16, R/W —
  write index `i`, 0 = oldest), `0x000D evtlog_entry` (u32, R/O = `(type<<24)|(boot<<16)|arg`),
  `0x000E evtlog_time` (u32, R/O = `uptime_s`). Enabled by `CONFIG_PUMP_ENABLE_EVENTLOG`
  (default y); capacity via `CONFIG_PUMP_EVENTLOG_CAPACITY` (default 256).
- **IR NEC transmitter** on the on-board IR LED (GPIO3): new `ir_blaster` module (RMT +
  NEC encoder, vendored from the Apache-2.0 esp-idf `ir_nec_transceiver` example). Send a
  frame by writing config-cluster attr `0x000A ir_nec` (u32 = `(address << 16) | command`);
  `ir_send_raw()` is also available. Enabled by `CONFIG_PUMP_ENABLE_IR` (default y).

### Changed
- **Pump drive is now 3-way — default BOTH.** `PUMP_MODE_BOTH` drives G1+G2 together so
  whichever driver is physically wired actuates the pump (no mode selection needed).
  `RELAY`/`TRANSISTOR` isolate to a single pin, freeing the other Grove pin for the
  moisture sensor (which auto-disables in BOTH). Mode is now the `0x0009 pump_mode` config
  attribute (0/1/2); the binary **EP12 Mode endpoint is removed** — Zigbee layout is now
  EP10 pump, EP11 auto-water, EP13 soil.

### Fixed — on-hardware bring-up (2026-07-15, ESP32-H2 v1.2 / ECO5)
- **Boot loop on real silicon:** the app image was stamped max chip rev v0.99 (ESP-IDF
  5.4 default), but the dev-kit is ECO5 = **v1.2**, so the bootloader rejected the app
  ("No bootable app partitions") ~2400×. Fixed with `CONFIG_ESP32H2_REV100_DEVELOPMENT=y`
  (image max rev → v1.99); flashing no longer needs `esptool --force`.
- **Boot robustness:** non-critical inits (status_led / moisture / scheduler / button /
  zigbee) now log-and-continue instead of `ESP_ERROR_CHECK`-aborting, so one dud
  peripheral can't reboot-loop the device (only `pump_control_init` stays fatal). App
  rollback disabled for first bring-up.
- **Verified on hardware:** boots stable, the Zigbee stack runs and retries network
  steering (no coordinator present yet) — no reboot loop.

### Changed
- **Button short-press now waters for 5 s** (`pump_run_for(BUTTON_PUMP_PULSE_S)`, a timed
  auto-off pulse) instead of a latching on/off toggle; pressing again mid-run cancels it.
  The RGB LED shows cyan (`LED_STATE_PUMPING`) for the pulse duration and the blue LED
  blinks on the press. Double-press still toggles auto-water; long-press still factory-resets.

### Fixed — post-implementation adversarial review (2026-07-15)
- **Deadlock:** the pump state callback was fired while holding the control mutex,
  inverting lock order against the Zigbee stack lock — could wedge with the pump ON.
  Callbacks are now always fired outside the lock.
- **Build:** set `CONFIG_ESPTOOLPY_FLASHSIZE_4MB` — the dual-OTA table overflows the
  H2 default 2 MB and failed the build.
- **Build:** added the per-application `ESP_ZB_ZR_CONFIG()/ESP_ZB_ZED_CONFIG()/…`
  macros (these are defined by each Espressif example, not shipped by the library).
- `zb_storage` partition subtype corrected `nvs → fat` (matches upstream tables).
- **OTA:** self-confirm the image (`esp_ota_mark_app_valid_cancel_rollback`) so a
  rollback-enabled OTA/serial image isn't reverted on the next reboot; gate the OTA
  value handler on `info.status == SUCCESS`.
- `pump_run_for()` on an already-running pump now re-arms the max-runtime watchdog;
  a failed watchdog-arm now fails safe (drives the pump OFF).
- Misc: guard the `0xFC00` cluster behind `CONFIG_PUMP_ENABLE_ZB_CONFIG_CLUSTER`,
  persist the button's auto-water toggle, add an NVS write mutex, remove dead Kconfig
  options, `#include "esp_system.h"`.

### Build — first real compile (ESP-IDF v5.4, esp32h2)
- Corrected managed-component pins: `esp-zboss-lib` has no `1.6.5+` (its numbering
  differs from `esp-zigbee-lib`) and `led_strip` tops out at `2.5.x`. Now
  `esp-zigbee-lib ~1.6.0` + `esp-zboss-lib ~1.6.0` + `led_strip ^2.5.0` → resolves to
  **1.6.8 / 1.6.4 / 2.5.5** (the pair Espressif's own examples use).
- `status_led.c`: use the `led_strip` **2.5.x** config API (`led_pixel_format` /
  `LED_PIXEL_FORMAT_GRB`) instead of the 3.x `color_component_format`; made
  `status_led.h` self-contained (`#include <stdbool.h>`).
- Result: **clean build**, no errors — `zigbee_device.c` (all `esp_zb` API, custom
  cluster, OTA, reporting, the added `ESP_ZB_*_CONFIG()` macros) compiles and links.

## [0.1.0] - 2026-07-15

Initial firmware for the M5Stack M5NanoH2 (ESP32-H2), built with ESP-IDF v5.4 and
the classic `esp_zb_*` API (`esp-zigbee-lib` 1.6.x).

> **Status:** compiles & links cleanly for **esp32h2** (ESP-IDF v5.4 — app image
> `0x9ee70` ≈ 643 KB, 59 % of the 1.5 MB OTA slot free). **Not yet flashed/run on real
> hardware** — on-device behaviour (Zigbee join, OTA, actuator timing) still to verify.

### Added
- **Two pump actuator modes** with a single safety-owning `pump_set()` choke-point:
  active-LOW relay channel (Grove G2 / GPIO2) and active-HIGH transistor/MOSFET
  channel (Grove G1 / GPIO1), mutually exclusive with safe park levels and a
  boot-safe OFF latched before the radio comes up (DESIGN §2).
- **Safety watchdog set:** one-shot `max_runtime_s` cutoff (default 300 s, hard ceiling
  3600 s), `min_off_time_s` cooldown, dry-run gate, Task Watchdog (TWDT), and a
  `PUMP_FLAG_*` status-flags bitmask surfaced over Zigbee.
- **Zigbee Router (ZCZR) device** with four endpoints — EP10 Pump (On/Off + config +
  OTA client), EP11 Auto-water, EP12 Mode, EP13 Soil (Relative Humidity 0x0405) —
  registered as one `esp_zb_ep_list_t`.
- **Custom configuration cluster `0xFC00`** on EP10 — a plain (non-manufacturer-
  specific) custom cluster — attributes 0x0000–0x0008 (runtime/cooldown, dry/wet
  thresholds, auto interval & duration, moisture calibration points, and a read-only
  status-flags attribute), persisted to NVS. (`0x131B` is used only for the OTA image.)
- **Soil-moisture sensing** via ADC oneshot on whichever Grove pin the active pump mode
  does not drive, with air/water calibration → 0–100 %, mode-change re-point, and
  fail-safe fault handling.
- **Interval auto-watering scheduler** gated by moisture hysteresis (dry/wet thresholds)
  and all pump safety; wall-clock scheduling is delegated to Home Assistant.
- **On-board button (GPIO9):** short-press toggles the pump, double-press toggles
  auto-water, long-press (>3 s) triggers factory reset.
- **Status LEDs:** WS2812 RGB pixel (power-enable GPIO10 driven HIGH first, data
  GPIO11) with a per-state color machine (boot / joining / idle / pumping / auto-wait /
  blocked / error / identify / config), plus a blue LED (GPIO4) activity blink on each
  Zigbee command.
- **Zigbee OTA firmware updates** (OTA Upgrade client on EP10) with a dual
  `ota_0`/`ota_1` partition layout.
- **NVS persistence** of `pump_settings_t` with defaults and factory-reset erase.
- **Integration assets:** Zigbee2MQTT external converter (`docs/zigbee2mqtt/`) and a
  Home Assistant blueprint (`docs/home-assistant/`), both authored under this repo's
  MIT license.
- Project docs: `docs/DESIGN.md` (firmware contract), `docs/REUSE.md` (reuse map),
  `docs/BUILD.md`, and compliance files (`LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md`).

[Unreleased]: https://github.com/ilia-ae/m5nanoh2-plant-pump/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/ilia-ae/m5nanoh2-plant-pump/releases/tag/v0.1.0
