<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Ilia Arestov -->

# Third-Party Notices — `plant_pump` component

This component is licensed under the **MIT License** (see `LICENSE`). It reuses or adapts
the third-party material listed below. This file is scoped to what actually ships inside
the component; the repository root carries a wider inventory that also covers the
application, docs and integration assets.

## 1. Espressif `esp-zigbee-sdk` examples — CC0-1.0 (public domain)

`src/zigbee_device.c` adapts the classic (`esp_zb_*` API) examples for: the platform
config + stack task + `esp_zb_app_signal_handler()` commissioning skeleton, multi-endpoint
and cluster-list composition, the plain custom-cluster attribute plumbing, attribute
reporting setup, and the OTA Upgrade client flow.

These example sources are dedicated to the public domain under **CC0-1.0** — no
attribution is legally required; provenance is recorded for hygiene.

- Source: https://github.com/espressif/esp-zigbee-sdk/tree/master/examples
- License: https://creativecommons.org/publicdomain/zero/1.0/legalcode

## 2. Espressif `esp-idf` RMT IR NEC transceiver example — Apache-2.0

`src/ir_blaster.c` **vendors near-verbatim** the NEC RMT encoder
(`rmt_new_ir_nec_encoder()` with its `encode` / `reset` / `del` callbacks, and the
`ir_nec_scan_code_t` / `ir_nec_encoder_config_t` types). That block carries its original
`SPDX-License-Identifier: Apache-2.0` header and Espressif copyright line inline, and is
clearly delimited in the file. The channel/carrier bring-up, the mutex-guarded blocking
send wrappers, `pp_ir_send_raw()` and the disabled-build stubs are original MIT code.

Compiled only when `CONFIG_PLANT_PUMP_ENABLE_IR=y` (default: only on `esp32h2`).

- Source: https://github.com/espressif/esp-idf/tree/master/examples/peripherals/rmt/ir_nec_transceiver
- License: https://www.apache.org/licenses/LICENSE-2.0

## 3. Espressif `esp-idf` ADC oneshot-read example — Apache-2.0

`src/moisture.c` adapts the ADC oneshot + calibration-handle usage (calibration
init/deinit, `adc_oneshot_read`, `adc_cali_raw_to_voltage`). The upstream SPDX header is
retained on anything copied verbatim.

Compiled only when `CONFIG_PLANT_PUMP_ENABLE_MOISTURE=y` (default: only on `esp32h2`).

- Source: https://github.com/espressif/esp-idf/tree/master/examples/peripherals/adc/oneshot_read
- License: https://www.apache.org/licenses/LICENSE-2.0

## 4. Managed dependencies — fetched at build time, not vendored

| Component | License |
|---|---|
| `espressif/led_strip` (WS2812 driver used by `src/status_led.c`) | Apache-2.0 |
| `espressif/esp-zigbee-lib` | Espressif license |
| `espressif/esp-zboss-lib` | ZBOSS / DSR Corporation license |

## 5. M5Stack documentation — MIT (board pin facts only)

The M5NanoH2 GPIO map (WS2812 data GPIO11 / power-enable GPIO10, blue LED GPIO4, button
GPIO9 active-LOW, IR GPIO3, Grove G1/G2) — in particular the load-bearing fact that
**GPIO10 must be driven HIGH to power the WS2812 before addressing it** — comes from
M5Stack's MIT-licensed documentation. GPIO numbers are facts, not code.

- https://docs.m5stack.com/en/core/M5NanoH2

## 6. Seeed Studio documentation — board pin facts only

The XIAO ESP32-C6 pad→GPIO map (D9 = GPIO20, D10 = GPIO18, BOOT button GPIO9, user LED
GPIO15 active-LOW) and the **mandatory RF-switch initialization** (GPIO3 LOW powers the
antenna switch, GPIO14 LOW selects the on-board ceramic antenna) come from Seeed's wiki.
Without that initialization 802.15.4 runs roughly 30 dB down and cannot join.

- https://wiki.seeedstudio.com/xiao_esp32c6_getting_started/

## 7. Clean-room references — nothing copied

GPL-3.0 community projects (candle-dribbler, zigbee-plant-waterer, a zigbee irrigation
controller) were studied **as architecture references only** during a clean-room
implementation. No source was copied — copying them would force this component to
GPL-3.0, which is deliberately avoided. The safety model, control loop, scheduler, LED
state machine, button semantics and NVS handling are original.
