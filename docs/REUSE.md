# ZigNode — Reuse Map (what we copy vs. what we write)

Consolidated from the four reuse-research passes (Espressif examples, M5Stack sources,
community firmware, integration assets). This is the actionable "reuse vs. write" decision
for the ESP-IDF + `esp-zigbee-sdk` firmware described in `docs/DESIGN.md`.

Our repo license is **MIT**.

## 1. Decision summary

Build on the **official `espressif/esp-zigbee-sdk` classic v1.x (`esp_zb_*`) examples plus
`espressif/esp-idf` peripheral examples** — permissively licensed (mostly CC0-1.0 / Unlicense
public-domain source files, ADC example Apache-2.0), version-matched to our `esp-zigbee-lib`
1.6.7 pin, and the same API our DESIGN.md targets. We **copy** the Zigbee stack/OTA/ADC/LED
boilerplate from Espressif, **port pin facts** (not code) from M5Stack's MIT docs — the one
load-bearing NanoH2 fact being "drive GPIO10 HIGH to power the WS2812 before talking to it on
GPIO11" — and **clean-room reimplement** the domain architecture (multi-endpoint, safety
watchdog, moisture control loop) from the best-fit community projects, which are GPL-3.0 or
unlicensed and therefore **design references only, never pasted**. Integration assets (Z2M
converter, HA blueprint) we author ourselves under our MIT license, using the already-drafted
converter skeleton and citing community blueprints as inspiration.

## 2. Reuse map

Pin `esp-zigbee-lib` to the **v1.x line**; the classic-API example folders are frozen at
esp-zigbee-sdk commit **`02e71c61`** (the `main` branch has since moved to the incompatible
v2.0 `ezb_*` API). Prefer the in-tree ESP-IDF copies where noted — they are guaranteed to build
against your IDF's expected lib version.

| Our module / artifact | Copy / adapt from (URL) | What to lift | What we write ourselves | Source LICENSE |
|---|---|---|---|---|
| **app_main.c** | esp-zigbee-sdk `esp_zigbee_HA_sample/HA_on_off_light` — https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_HA_sample/HA_on_off_light | `esp_zb_platform_config()`, `nvs_flash_init()`, `esp_zb_init()`, `esp_zb_task` FreeRTOS thread and the `esp_zb_app_signal_handler()` commissioning state machine (skip-startup / first-start / reboot / steering / leave). | Boot-safe init **order** (pump_control_init first, before radios — DESIGN §2), callback wiring between modules, subsystem startup. | CC0-1.0 |
| **pump_control.[ch]** | On/Off server GPIO-drive from `HA_on_off_light`/`esp_zb_light.c` (URL above) | The `ESP_ZB_CORE_SET_ATTR_VALUE_CB_ID` → GPIO write pattern (map the light's on/off attribute to the pump pin). | All safety logic: single `pump_set()` choke-point, relay/transistor mutual-exclusion + park levels, `max_runtime_s` one-shot `esp_timer` watchdog, `min_off_time_s` cooldown, dry-run gate, `PUMP_FLAG_*` bitmask. Architecture clean-roomed from **komal** dry-run safety-timeout + **zigbee-plant-waterer** control loop (both GPL-3.0 — reference only). | CC0-1.0 (Espressif); GPL-3.0 refs not copied |
| **moisture.[ch]** | esp-idf `examples/peripherals/adc/oneshot_read` — https://github.com/espressif/esp-idf/tree/master/examples/peripherals/adc/oneshot_read | `example_adc_calibration_init()/deinit()`, `adc_oneshot_new_unit` + `adc_oneshot_config_channel` + `adc_oneshot_read`, `adc_cali_raw_to_voltage` (curve/line-fit) → mV. Copy near-verbatim (ESP32-H2 supported). | The 2-pin free-pin selection (read the Grove pin the active pump mode does NOT drive — DESIGN §1), raw→% mapping via air/water cal points, `moisture_on_mode_change()` re-point + collision disable, fail-safe fault handling. andi38 custom-cluster+ADC design is an **unlicensed** clean-room ref only. | Apache-2.0 |
| **scheduler.[ch]** | **Not found — write from scratch.** | — | Interval auto-watering gated by moisture hysteresis (dry/wet thresholds) + all pump safety. Firmware does interval-only; wall-clock is HA's job (DESIGN §3). Architecture clean-roomed from **zigbee-plant-waterer** threshold loop + **komal** watchdog (GPL-3.0 — reference only). | GPL-3.0 refs not copied |
| **status_led.[ch]** | esp-idf `examples/peripherals/rmt/led_strip` — https://github.com/espressif/esp-idf/tree/master/examples/peripherals/rmt/led_strip — **or** managed component `espressif/led_strip` (ESP Component Registry) | Either `led_strip_encoder.c/.h` + RMT TX setup + `hsv2rgb` (raw), or the higher-level `led_strip_new_rmt_device()` API (less code, production-preferred). WS2812 / `LED_PIXEL_FORMAT_GRB` on GPIO11. | **GPIO10 power-enable HIGH first** (M5Stack fact, ported not copied), the LED state-color machine (boot/joining/idle/pumping/auto-wait/blocked/error/identify/config — DESIGN §5), blue-LED GPIO4 activity blink. candle-dribbler LED status machine is a GPL clean-room ref only. | Unlicense OR CC0-1.0 (raw); Apache-2.0 (managed component); M5Stack pin fact MIT |
| **button.[ch]** | M5Stack NanoH2 button doc — https://docs.m5stack.com/en/arduino/m5nanoh2/button (Arduino, **port logic not code**) | Fact/pattern only: GPIO9, `INPUT_PULLUP`, active-LOW, ~20 ms debounce + long-press threshold. | ESP-IDF GPIO impl + our richer semantics: short=5 s water pulse, double=toggle auto-water, long >3 s=factory reset. candle-dribbler join/leave button is a GPL clean-room ref only. | MIT (docs) |
| **nvs_store.[ch]** | **Not found as a dedicated Espressif example in the research — write from scratch.** | `nvs_flash_init()` already comes in the app_main boilerplate. | `pump_settings_t` blob persist/load, defaults, factory-reset erase. NVS + factory-reset pattern seen in **SmartHomeScene** (`0xFDCD` sensor) is **unlicensed** — clean-room ref only. | (write from scratch) |
| **zigbee_device.[ch]** | esp-zigbee-sdk `esp_zigbee_customized_devices/customized_server` (multi-EP) — https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_customized_devices/customized_server — + `HA_temperature_sensor` (reporting) — https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_HA_sample/HA_temperature_sensor | Endpoint-list composition: build `esp_zb_ep_list_t`, per-EP `esp_zb_cluster_list_t`, call `esp_zb_ep_list_add_ep()` **once per endpoint** (repeat for EP10-13). Reporting setup: fill `esp_zb_zcl_reporting_info_t` + `esp_zb_zcl_update_reporting_info()`; push with `esp_zb_zcl_set_attribute_val()`. | Our exact EP10-13 layout + Basic/Identify/On-Off cluster set, the single action-handler dispatch on `dst_endpoint` (EP10→pump_set, EP11→scheduler; pump mode via config attr 0x0009), Router (ZCZR) role. candle-dribbler device/endpoint abstraction is a GPL clean-room ref only. | CC0-1.0 |
| **Custom cluster 0xFC00** | esp-zigbee-sdk `customized_server` (+ `customized_client`) (URL above) | `esp_zb_zcl_attr_list_create(0xFC00)`, add manufacturer-specific attrs, `esp_zb_cluster_list_add_custom_cluster()`; r/w via core action handler. (v2.0 `data_producer`/`data_consumer` define a literal custom cluster-ID but use the new `ezb_*` API — cite only if adopting v2.0.) | Our attribute set 0x0000-0x0008 with mfr code **0x131B**, NVS wiring, read-only status-flags attr. andi38's `0xff00`+reporting is an **unlicensed** clean-room ref only. | CC0-1.0 |
| **OTA (Zigbee)** | esp-zigbee-sdk `esp_zigbee_ota/ota_client` (+ `ota_server`) — https://github.com/espressif/esp-zigbee-sdk/tree/02e71c61/examples/esp_zigbee_ota/ota_client | `ota_client` device side ~verbatim: OTA Upgrade cluster query/download/`esp_ota_*` write/verify/reboot (ESP32-H2 supported). `ota_server` (or ZHA/Z2M) pushes the `.ota-file.zigbee`. | Wiring into our EP10 OTA client cluster; dual `ota_0/ota_1` partition table (the M5Stack-blessed "Zigbee ZCZR 4MB with spiffs" layout confirms dual-OTA works on NanoH2 — MIT docs). | CC0-1.0 |
| **Z2M external converter** | Already-drafted skeleton in the integrations research: `docs/zigbee2mqtt/zignode.js` (uses `zigbee-herdsman-converters` `modernExtend`; shape from Third-Reality soil-sensor converter) | Lift the drafted skeleton ~verbatim: `deviceEndpoints`, `onOff` (multiEndpoint), `deviceAddCustomCluster('plantPumpConfig', 0xFC00, mfr 0x131B)`, `cfgNum()` helper for attrs 0x0000-0x0008, `humidity({endpointNames:['soil']})`, `meta.multiEndpoint`. | Sync `zigbeeModel`/`vendor` to the exact Basic-cluster strings the firmware reports (`zigbee_device.c`), verify humidity ×100 scale + mfr-code-on-read. Ours to own under repo MIT. | ours (MIT); `modernExtend` runtime is MIT |
| **HA blueprint** | **No permissively-licensed blueprint to vendor — write our own.** Inspiration (all **no explicit license**, link don't copy): Multi Zone Irrigation (TheFreaker86) https://community.home-assistant.io/t/multi-zone-irrigation-multi-valve-sensor-driven/1006378 ; Automated Plant Watering v1 (genebean) https://community.home-assistant.io/t/automated-plant-watering-v1/744631 ; Smart Garden Irrigation V1.0 (AbleMonster) https://community.home-assistant.io/t/smart-garden-irrigation-v1-0-beta/903307 | Structure/ideas only (time-of-day + moisture trigger + max-runtime safety + rain veto). | Our own minimal blueprint under `docs/home-assistant/` from 3 standard HA primitives: `platform: time` trigger, `platform: numeric_state` on `sensor.<dev>_soil` (below dry / above wet), pump-on `for:` timeout → `switch.turn_off` (mirrors firmware attr 0x0000). Entity map: `switch.<dev>_pump` / `_auto`, `sensor.<dev>_soil`. | ours (MIT) |

Notes carried from research:
- **IR TX (GPIO3)** is an optional feature; if built, port from esp-idf `examples/peripherals/rmt/ir_nec_transceiver` (CC0/public-domain), M5Stack pin fact only.
- **Pin map is 100% corroborated** by M5Stack's own docs + board-package convention (RGB data 11 / RGB pwr 10 / blue LED 4 / button 9 / IR 3 / Grove SDA 2 / SCL 1). Nothing to change.

## 3. License compliance note

Our repo is MIT. Handle each upstream class as follows:

- **CC0-1.0 / Unlicense (public domain) — most esp-zigbee-sdk example `.c/.h` + the RMT led_strip example.** No attribution obligation. Still **keep the original `SPDX-License-Identifier` header** on any file copied verbatim (zero legal risk, good provenance hygiene). MIT-compatible.
- **Apache-2.0 — esp-idf ADC `oneshot_read`, the `espressif/led_strip` managed component, and the esp-zigbee-sdk/esp-idf repos as a whole.** Apache-2.0 is MIT-compatible. When copying a file: (a) **retain the upstream `SPDX-License-Identifier: Apache-2.0` + Espressif copyright line** at the top of that file unchanged, and (b) add a repo-root **`NOTICE`** / `THIRD_PARTY_NOTICES.md` listing the Espressif Apache-2.0 origins with a copy of the Apache-2.0 license text. Our root `LICENSE` (MIT) governs our original code; the per-file headers govern the copied files. The `led_strip` managed component is pulled via `idf_component.yml` (not vendored) so it needs only the NOTICE entry, no in-tree header.
- **MIT — M5Stack docs (`m5-docs`), `M5_Hardware` schematic, `Arduino-IRremote`.** Pin numbers / GPIO facts are not copyrightable and can be mirrored freely; if any doc code snippet is copied, add MIT attribution. We only port logic, so this is minimal.
- **GPL-3.0 — candle-dribbler, zigbee-plant-waterer, komal zigbee-irrigation-controller.** **Do not copy source.** Copying verbatim would force our firmware to GPL-3.0. Use strictly as **clean-room architecture references**, reimplemented on top of the Apache/CC0 Espressif SDK. Steer clear unless we make a deliberate decision to relicense the whole firmware GPL-3.0.
- **No LICENSE (all-rights-reserved) — andi38, vdomos, SmartHomeScene, and every HA blueprint above.** Default all-rights-reserved. **Reference/learning only, never paste.** Reimplement the pattern from the Apache SDK; author integration assets ourselves.

## 4. Concrete next-step lift list (ordered)

1. **Pin the SDK.** In `main/idf_component.yml` pin `espressif/esp-zigbee-lib` to the v1.x line (classic `esp_zb_*`); target esp32h2, IDF v5.4. Start the skeleton from the in-tree, guaranteed-build **`esp-idf/examples/zigbee/light_sample/HA_on_off_light`**.
2. **Commissioning boilerplate → `app_main.c` + `zigbee_device.c`.** Copy `esp_zb_platform_config()`, `esp_zb_task`, and `esp_zb_app_signal_handler()` from `HA_on_off_light` (`02e71c61`). Then impose our boot-safe order: `pump_control_init()` first.
3. **On/Off → GPIO drive → `pump_control.c`.** Copy the `SET_ATTR` → GPIO write from `esp_zb_light.c`; wrap it with our `pump_set()` choke-point + safety (max-runtime `esp_timer`, min-off, dry-run, mode park levels, flags).
4. **Multi-endpoint composition → `zigbee_device.c`.** Copy the `esp_zb_ep_list_add_ep()` pattern from `customized_server`; build EP10 (pump) / EP11 (auto) / EP13 (soil), one `esp_zb_device_register()` (pump mode is the 0x0009 config attr, not an endpoint).
5. **Custom cluster 0xFC00 → `zigbee_device.c`.** From `customized_server`: `esp_zb_zcl_attr_list_create(0xFC00)` + add attrs 0x0000-0x0008 with mfr code 0x131B + `add_custom_cluster`; route r/w through the action handler to settings + NVS.
6. **Reporting → `zigbee_device.c`.** Copy `esp_zb_zcl_reporting_info_t` + `esp_zb_zcl_update_reporting_info()` from `HA_temperature_sensor`; apply to EP10 On/Off and EP13 **Relative Humidity 0x0405** (swap cluster/attr IDs).
7. **OTA client → `zigbee_device.c`.** Copy `ota_client` from `esp_zigbee_ota`; wire to EP10 OTA cluster; set dual `ota_0/ota_1` partition table.
8. **ADC → `moisture.c`.** Copy `example_adc_calibration_init()/deinit()` + oneshot read from `adc/oneshot_read`; add free-pin selection, raw→% cal mapping, mode-change re-point.
9. **WS2812 → `status_led.c`.** Add `espressif/led_strip` managed component (or copy `led_strip_encoder.c/.h`); **drive GPIO10 HIGH first**, then implement the DESIGN §5 state-color machine + GPIO4 activity blink.
10. **Z2M converter → `docs/zigbee2mqtt/zignode.js`.** Drop in the drafted skeleton; sync `zigbeeModel`/`vendor` to the firmware's Basic-cluster strings; verify humidity scale + mfr-code-on-read.
11. **Write-from-scratch (no upstream lift):** `scheduler.[ch]`, `button.[ch]`, `nvs_store.[ch]`, the LED state machine, and the `docs/home-assistant/` blueprint — clean-roomed from the GPL/unlicensed references for architecture only, shipped under our MIT license.
12. **Compliance housekeeping:** add repo-root `NOTICE` / `THIRD_PARTY_NOTICES.md` for the Apache-2.0 Espressif origins; keep every copied file's original SPDX header intact.
