/*
 * nvs_store.h — persist the runtime-tunable settings (survives reboot/OTA).
 * Uses the DEFAULT nvs partition (separate from the Zigbee stack's zb_storage).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "pump_control.h"

typedef struct {
    pump_mode_t mode;
    uint16_t    max_runtime_s;
    uint16_t    min_off_time_s;
    uint8_t     dry_threshold_pct;
    uint8_t     wet_threshold_pct;
    uint32_t    auto_interval_s;
    uint16_t    auto_duration_s;
    uint16_t    moist_raw_air;
    uint16_t    moist_raw_water;
    bool        auto_enabled;
    bool        moisture_enabled;
} pump_settings_t;

/* Shared in-RAM settings snapshot, owned by nvs_store. Mutate a field then call
 * pp_pump_settings_save_field() to persist (used by the Zigbee handler + button). */
extern pump_settings_t pp_g_settings;

void pp_nvs_store_init(void);   /* nvs_flash_init() (default partition) + prepare pp_g_settings */
/* Loads persisted settings into pp_g_settings (defaults for missing fields) and copies to *out. */
void pp_pump_settings_load(pump_settings_t *out);
/* Copies *s into pp_g_settings (if non-NULL) and persists pp_g_settings. */
void pp_pump_settings_save(const pump_settings_t *s);
/* Persists the current pp_g_settings snapshot. */
void pp_pump_settings_save_field(void);
