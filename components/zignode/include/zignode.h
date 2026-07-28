/*
 * zignode.h — public API of the zignode component.
 *
 * A modular ESP32 Zigbee/Wi-Fi node for the M5Stack NanoH2 (ESP32-H2) and the Seeed
 * Studio XIAO ESP32-C6 (bare or on the Expansion Base). The component owns everything via
 * a board-selectable module registry; its flagship module is the safety-gated pump
 * driver (max-runtime watchdog, min-off cooldown, dry-run gate), soil-moisture reading,
 * auto-watering, the status LED, button gestures, a persistent event log, and the Zigbee
 * Router endpoints with an OTA client.
 *
 * Minimal application:
 *
 *     #include "zignode.h"
 *     void app_main(void)
 *     {
 *         zignode_config_t cfg = ZIGNODE_CONFIG_DEFAULT();
 *         ESP_ERROR_CHECK(zignode_run(&cfg));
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
#include <stdint.h>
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

    /* ---- Zigbee identity. NULL/0 keeps the component's own values, which is what the
     * reference firmware uses. Anyone shipping a different product needs these: a device that
     * announces itself as "ilia-ae / ZigNode.C6" will be picked up by THIS project's
     * Zigbee2MQTT converter, which is wrong for anything that is not this pump.
     *
     * Plain C strings — the ZCL length prefix is added for you. manufacturer and model are
     * capped at 32 characters by the spec. ---- */
    const char *manufacturer;      /* Basic 0x0004; NULL = "ilia-ae"                        */
    const char *model;             /* Basic 0x0005; NULL = the per-board default            */
    const char *sw_build_id;       /* Basic 0x4000 — what HA shows as "firmware version"    */

    /* ---- OTA image identity. A coordinator matches an image on manufacturer code + image
     * type ALONE, so two products sharing them can be handed each other's firmware. Change
     * these together with the identity above. 0 = the component's configured value. ---- */
    uint16_t ota_manufacturer;     /* 0 = 0x131B                                            */
    uint16_t ota_image_type;       /* 0 = CONFIG_ZIGNODE_OTA_IMAGE_TYPE (per board)       */
    uint32_t ota_file_version;     /* 0 = CONFIG_ZIGNODE_OTA_FILE_VERSION                */

    /* Channel mask for joining. 0 = every channel. Pinning it to your coordinator's channel
     * turns a minutes-long scan into a second. */
    uint32_t zb_channel_mask;
} zignode_config_t;

/* Defaults reproduce the reference firmware's behaviour exactly. */
#define ZIGNODE_CONFIG_DEFAULT() ((zignode_config_t){ \
    .init_nvs        = true,                                \
    .mark_app_valid  = true,                                \
})

/* Bring up everything except the radio, in a load-bearing order: the pump is parked OFF
 * before NVS, the board (RF switch/antenna on the C6), settings, LED, sensor, scheduler,
 * button and IR come up. Returns the first FATAL error (a pump-control failure); every
 * non-critical subsystem logs and continues so one dud peripheral cannot reboot-loop the
 * device. `cfg` may be NULL to accept all defaults. */
esp_err_t zignode_init(const zignode_config_t *cfg);

/* Start the Zigbee stack (and confirm the OTA image if configured). Call after
 * zignode_init(). */
esp_err_t zignode_start(void);

/* zignode_init() followed by zignode_start(). */
esp_err_t zignode_run(const zignode_config_t *cfg);

/* Component version string, e.g. "1.1.0". */
const char *zignode_version(void);

#ifdef __cplusplus
}
#endif
