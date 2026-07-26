<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Ilia Arestov -->

# Third-Party Notices

This project (M5NanoH2 Plant Pump firmware) is licensed under the **MIT License**
(see `LICENSE`). It reuses, adapts, or references the third-party materials listed
below. Attribution and license terms follow. Where a file was copied verbatim, its
original upstream `SPDX-License-Identifier` header is retained in-tree; the mapping
of which module draws on which upstream is documented in `docs/REUSE.md`.

## 1. Espressif — `esp-zigbee-sdk` examples (public domain, CC0-1.0)

The Zigbee stack init, commissioning state machine, multi-endpoint/cluster
composition, custom-cluster plumbing, attribute reporting, and OTA-client flow are
adapted from the classic (`esp_zb_*` API) examples of the Espressif
`esp-zigbee-sdk`, pinned at commit `02e71c61` (the `esp-zigbee-lib` 1.6.x line).
These example source files are dedicated to the public domain under **CC0-1.0**;
no attribution is legally required, but provenance is recorded here for hygiene.

| Example | Used for | URL |
|---|---|---|
| `esp_zigbee_HA_sample/HA_on_off_light` | `esp_zb_platform_config()`, `esp_zb_task`, `esp_zb_app_signal_handler()` commissioning skeleton (`app_main.c`, `zigbee_device.c`) | https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_HA_sample/HA_on_off_light |
| `esp_zigbee_HA_sample/HA_temperature_sensor` | `esp_zb_zcl_reporting_info_t` + `esp_zb_zcl_update_reporting_info()` reporting setup (`zigbee_device.c`) | https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_HA_sample/HA_temperature_sensor |
| `esp_zigbee_customized_devices/customized_server` (+ `customized_client`) | Multi-endpoint list composition (EP10–13) and custom cluster `0xFC00` attribute list (`zigbee_device.c`) | https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_customized_devices/customized_server |
| `esp_zigbee_ota/ota_client` (+ `ota_server`) | Zigbee OTA Upgrade client flow wired to EP10 (`zigbee_device.c`) | https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_ota/ota_client |

License text: https://creativecommons.org/publicdomain/zero/1.0/legalcode

## 2. Espressif — `esp-idf` peripheral examples

### ADC oneshot read — Apache-2.0

The soil-moisture ADC path (`example_adc_calibration_init()/deinit()`, oneshot
`adc_oneshot_read`, `adc_cali_raw_to_voltage`) in `moisture.c` is adapted from the
ESP-IDF ADC oneshot example, licensed **Apache-2.0**. The upstream
`SPDX-License-Identifier: Apache-2.0` + Espressif copyright header is retained on any
file copied verbatim, and this origin is also named in the repo-root `NOTICE`.

- URL: https://github.com/espressif/esp-idf/tree/master/examples/peripherals/adc/oneshot_read
- License: https://www.apache.org/licenses/LICENSE-2.0

### RMT `led_strip` example — Unlicense / CC0-1.0 (public domain)

The low-level WS2812 RMT encoder + `hsv2rgb` reference (an alternative to the managed
component below) comes from the ESP-IDF RMT `led_strip` example, released into the
public domain (**Unlicense / CC0-1.0**). Used as reference/fallback for
`status_led.c`; no attribution required.

- URL: https://github.com/espressif/esp-idf/tree/master/examples/peripherals/rmt/led_strip

### RMT IR NEC transceiver — Apache-2.0 — optional

The optional IR-TX feature (`main/ir_blaster.c`, GPIO3, gated by `CONFIG_PLANT_PUMP_ENABLE_IR`)
vendors the NEC RMT encoder (`rmt_new_ir_nec_encoder` + its `encode`/`reset`/`del`
callbacks and the `ir_nec_scan_code_t` / `ir_nec_encoder_config_t` types) near-verbatim
from the ESP-IDF RMT IR NEC transceiver example. That block carries its original
**Apache-2.0** SPDX header (SPDX-FileCopyrightText: 2021-2022 Espressif Systems) inline
in `ir_blaster.c`. The channel/carrier bring-up, the mutex-guarded blocking send
wrappers, `ir_send_raw` and the disabled-build stubs are our own (MIT).

- URL: https://github.com/espressif/esp-idf/tree/master/examples/peripherals/rmt/ir_nec_transceiver
- License: https://www.apache.org/licenses/LICENSE-2.0

## 3. Espressif — `espressif/led_strip` managed component (Apache-2.0)

`status_led.c` drives the WS2812 pixel through the higher-level `led_strip`
managed component, pulled at build time via `main/idf_component.yml`
(`espressif/led_strip: "^3.0.0"`). It is **not vendored** into this tree — it is
fetched by the ESP-IDF component manager — so it needs only this NOTICE entry, not an
in-tree header. Licensed **Apache-2.0**, copyright Espressif Systems.

- Component: https://components.espressif.com/components/espressif/led_strip
- Source: https://github.com/espressif/idf-extra-components/tree/master/led_strip
- License: https://www.apache.org/licenses/LICENSE-2.0

The `espressif/esp-zigbee-lib` and `espressif/esp-zboss-lib` managed components
(pinned `~1.6.7` in `idf_component.yml`) are likewise fetched at build time and remain
under their own Espressif / ZBOSS (DSR Corporation) licenses.

## 4. M5Stack documentation — MIT (pin facts only)

Board GPIO facts for the M5NanoH2 (RGB data GPIO11 / RGB power-enable GPIO10 / blue
LED GPIO4 / button GPIO9, active-LOW / IR GPIO3 / Grove SDA GPIO2 / SCL GPIO1), and
in particular the load-bearing fact that **GPIO10 must be driven HIGH to power the
WS2812 before addressing it on GPIO11**, were taken from M5Stack's MIT-licensed
documentation. GPIO numbers are not copyrightable; we port the facts/logic, not code.

- Button doc: https://docs.m5stack.com/en/arduino/m5nanoh2/button
- Board docs: https://docs.m5stack.com/en/core/M5NanoH2
- License: MIT (M5Stack `m5-docs`)

## 5. Clean-room architecture references — NOT copied

The following community projects were studied **only as architecture references**
during a clean-room reimplementation. **No source code from them was copied.** The
domain logic (multi-endpoint device model, safety watchdog / dry-run gate, moisture
control loop, interval scheduler, LED status machine, button semantics, NVS
factory-reset) was reimplemented from scratch on top of the permissive Espressif SDK.

### GPL-3.0 (must not be copied — would force this firmware to GPL-3.0)

| Project | Referenced for (architecture only) |
|---|---|
| **candle-dribbler** | Multi-endpoint device/cluster abstraction, LED status machine, join/leave button pattern |
| **zigbee-plant-waterer** | Moisture-threshold control loop, interval auto-watering structure |
| **komal** zigbee-irrigation-controller | Dry-run detection + safety-timeout watchdog pattern |

These are **GPL-3.0**. They were used as design references only; copying their source
would require relicensing this firmware under GPL-3.0, which we deliberately avoid.

### No explicit license (all-rights-reserved — reference/learning only)

`andi38` (custom-cluster + ADC reporting design), `vdomos`, and `SmartHomeScene`
(NVS + factory-reset pattern) carry no license and are therefore all-rights-reserved.
They were used as learning references only; nothing was pasted. The Home Assistant
community blueprints listed in `docs/REUSE.md` (no explicit license) were likewise
consulted for structure only — our blueprint under `docs/home-assistant/` is authored
from scratch under this repo's MIT license.

---

See `docs/REUSE.md` for the full per-module reuse map and the license-handling policy.
