/*
 * plant_pump.h — public API of the plant_pump component.
 *
 * A Zigbee plant-watering pump controller for the M5Stack NanoH2 (ESP32-H2) and the
 * Seeed Studio XIAO ESP32-C6. The component owns everything: the safety-gated pump
 * driver (max-runtime watchdog, min-off cooldown, dry-run gate), soil-moisture reading,
 * auto-watering, the status LED, button gestures, a persistent event log, and the Zigbee
 * Router endpoints with an OTA client.
 *
 * Minimal application:
 *
 *     #include "plant_pump.h"
 *     void app_main(void)
 *     {
 *         plant_pump_config_t cfg = PLANT_PUMP_CONFIG_DEFAULT();
 *         ESP_ERROR_CHECK(plant_pump_run(&cfg));
 *     }
 *
 * The two-call form (init + start) exists so an application can do work after all local
 * subsystems are up and the pump is provably parked OFF, but before any radio is brought
 * up — the right seam for e.g. Wi-Fi/802.15.4 coexistence setup on the ESP32-C6.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Let the component initialize NVS (nvs_flash_init + erase-and-retry on corruption).
     * Set false if the application already initialized NVS itself. Default: true. */
    bool init_nvs;

    /* Let the component decide whether a freshly installed image keeps running, so the
     * bootloader's rollback watchdog can revert a bad one. It confirms the image only after
     * the pump is parked, Zigbee has joined and some uptime has passed (with a fallback for
     * an unreachable coordinator) — not merely because init returned. No-op unless the image
     * is in the pending-verify state. Set false only if your application owns the
     * esp_ota_mark_app_valid_cancel_rollback() decision itself. Default: true. */
    bool mark_app_valid;
} plant_pump_config_t;

/* Defaults reproduce the reference firmware's behaviour exactly. */
#define PLANT_PUMP_CONFIG_DEFAULT() ((plant_pump_config_t){ \
    .init_nvs        = true,                                \
    .mark_app_valid  = true,                                \
})

/* Bring up everything except the radio, in a load-bearing order: the pump is parked OFF
 * before NVS, the board (RF switch/antenna on the C6), settings, LED, sensor, scheduler,
 * button and IR come up. Returns the first FATAL error (a pump-control failure); every
 * non-critical subsystem logs and continues so one dud peripheral cannot reboot-loop the
 * device. `cfg` may be NULL to accept all defaults. */
esp_err_t plant_pump_init(const plant_pump_config_t *cfg);

/* Start the Zigbee stack (and confirm the OTA image if configured). Call after
 * plant_pump_init(). */
esp_err_t plant_pump_start(void);

/* plant_pump_init() followed by plant_pump_start(). */
esp_err_t plant_pump_run(const plant_pump_config_t *cfg);

/* Component version string, e.g. "1.1.0". */
const char *plant_pump_version(void);

#ifdef __cplusplus
}
#endif
