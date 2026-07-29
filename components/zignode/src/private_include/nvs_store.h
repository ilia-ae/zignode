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
 * zn_pump_settings_save_field() to persist (used by the Zigbee handler + button). */
/* The component's single settings instance. An accessor rather than an extern global: a
 * component that exports mutable state couples every consumer to it and makes the storage
 * impossible to change later without touching them all.
 *
 * Not a copy, and not thread-safe by design — every writer runs in the Zigbee stack task or
 * during init, and pretending otherwise with a lock nobody needs would be theatre. Callers
 * that mutate must call zn_pump_settings_save_field() to persist. */
pump_settings_t *zn_settings(void);

void zn_nvs_store_init(void);   /* nvs_flash_init() (default partition) + prepare the settings */
/* Loads persisted settings into the settings (defaults for missing fields) and copies to *out. */
void zn_pump_settings_load(pump_settings_t *out);
/* Copies *s into the settings (if non-NULL) and persists the settings. */
void zn_pump_settings_save(const pump_settings_t *s);
/* Persists the current the settings snapshot. */
void zn_pump_settings_save_field(void);

/* Clear every persisted app setting — the factory-reset half that is NOT Zigbee. Erases the whole
 * app NVS namespace (pump settings, watering program + budgets, antenna, display orientation,
 * panel autostart, Wi-Fi credentials, lifetime run counter). The event log is a separate partition
 * and is left intact on purpose: it holds no credentials and records why the reset happened.
 * Commits before returning, because the caller reboots immediately afterwards. */
esp_err_t zn_settings_factory_erase(void);
