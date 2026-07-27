# Changelog

All notable changes to the `plant_pump` component are documented here.
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and the project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.1.0] — 2026-07-27

Second board, a real automation engine, and a private update path. The H2
behaviour is unchanged; everything new is either shared or gated behind
`SOC_WIFI_SUPPORTED` so the H2 image never grows.

### Added
- **Seeed Studio XIAO ESP32-C6 support** alongside the M5Stack NanoH2. A board
  descriptor (`pp_board()`, weak-linked) replaces the old `#if` pin macros, so a
  third board is a new descriptor, not an edit to the component.
- **Watering-program engine** — up to 8 rules of *trigger + conditions + action*
  (time-of-day with a weekday mask / every-N-minutes / soil-moisture threshold),
  editable over Zigbee (cursor + staged commit on cluster `0xFC00`) and, on the
  C6, over HTTP. Everything is **disabled by default**.
- **Direct Zigbee sensor binding** — a client-role Soil Moisture cluster (`0x0408`)
  lets an external battery sensor report straight to the pump for true autonomy.
- **Time source** — ZCL Time from the coordinator (both boards) and SNTP on the
  C6; time-of-day rules refuse to run (fail-closed) when no clock is available.
- **C6 Wi-Fi + web panel** — separate Zigbee / Wi-Fi / clock telemetry panels,
  a dedicated pump block with a self-stopping timed dose, rules editor, event
  log, radio stats, a gateway-reachability ping, energy estimate, and CPU / RAM /
  chip-temperature. Wi-Fi runs the C6 as a Zigbee **End Device** with an
  adjustable poll rate for stable coexistence. The web page is optional, can be
  toggled and its autostart persisted from Zigbee, and its HTTP Basic auth is
  **off by default**.
- **Programmable antenna switch** — on boards with a u.FL connector the on-board
  ceramic / external antenna choice is settable and persisted in NVS.
- **Private OTA** — Zigbee OTA (H2 + C6) and HTTP upload (C6), with bootloader
  rollback and a health-gated image confirm (pump parked + Zigbee joined).

### Fixed
- **Fail-open auto-watering** — in `PUMP_MODE_BOTH` the dry check evaluated true
  regardless of moisture; the engine is now fail-closed (a moisture condition
  with no fresh reading does not water).

## [1.0.0] — 2026-07-15

### Added
- Initial release: Zigbee plant-watering pump controller for the M5Stack NanoH2
  (ESP32-H2) — safety-gated pump driver (max-runtime watchdog, min-off cooldown,
  dry-run gate, 3-way relay/MOSFET drive), soil-moisture auto-watering, status
  LED, button gestures, a wear-safe persistent event log, and Zigbee Router
  endpoints with an OTA client.

[1.1.0]: https://github.com/ilia-ae/m5nanoh2-plant-pump/releases/tag/v1.1.0
[1.0.0]: https://github.com/ilia-ae/m5nanoh2-plant-pump/releases/tag/v1.0.0
