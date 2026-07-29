/*
 * nvs_store.c — persist the runtime-tunable settings as one blob in the DEFAULT
 * nvs partition (separate from the Zigbee stack's own zb_storage). Clean-room
 * implementation (no third-party code).
 *
 * The whole pump_settings_t is stored as a single blob under one key. That keeps
 * writes atomic (one set_blob + commit) and makes "missing / first boot / wrong
 * size" trivial to detect: any of those falls back to the app_config.h defaults.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "nvs_store.h"      /* pulls pump_control.h -> pump_mode_t, needed by app_config.h below */
#include "app_config.h"
#include "zn_internal.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <string.h>

static const char *TAG = "nvs";

/* NVS namespace kept as "plantpump" across the zignode rename ON PURPOSE: it is a persistence
 * contract — renaming it would make an OTA'd device look in a fresh namespace and silently reset
 * every saved setting. It is invisible to users (a flash key), so there is no reason to churn it. */
#define NVS_NS   "plantpump"   /* our settings namespace (not the zb_storage one) */
#define CFG_KEY  "pumpcfg"     /* single blob holding the whole pump_settings_t    */

/* The one shared in-RAM snapshot, defined here and referenced everywhere else. */
static pump_settings_t s_settings;

pump_settings_t *zn_settings(void) { return &s_settings; }

/* Serializes persist() so the button task and the Zigbee task can't interleave a
 * blob write. Created in zn_nvs_store_init(). */
static SemaphoreHandle_t s_save_lock;

/* Fill s_settings from the compile-time defaults (first boot / corrupt / missing). */
static void load_defaults(void)
{
    s_settings = (pump_settings_t){
        .mode              = DEFAULT_PUMP_MODE,
        .max_runtime_s     = DEFAULT_MAX_RUNTIME_S,
        .min_off_time_s    = DEFAULT_MIN_OFF_TIME_S,
        .dry_threshold_pct = DEFAULT_DRY_THRESHOLD_PCT,
        .wet_threshold_pct = DEFAULT_WET_THRESHOLD_PCT,
        .auto_interval_s   = DEFAULT_AUTO_INTERVAL_S,
        .auto_duration_s   = DEFAULT_AUTO_DURATION_S,
        .moist_raw_air     = DEFAULT_MOIST_RAW_AIR,
        .moist_raw_water   = DEFAULT_MOIST_RAW_WATER,
        .auto_enabled      = DEFAULT_AUTO_ENABLED,
        .moisture_enabled  = DEFAULT_MOISTURE_ENABLED,
    };
}

/* Write the current s_settings blob and commit. Returns ESP_OK on success. */
static esp_err_t persist(void)
{
    if (s_save_lock) xSemaphoreTake(s_save_lock, portMAX_DELAY);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(rw) failed: %s", esp_err_to_name(err));
        if (s_save_lock) xSemaphoreGive(s_save_lock);
        return err;
    }

    err = nvs_set_blob(h, CFG_KEY, &s_settings, sizeof(s_settings));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "settings save failed: %s", esp_err_to_name(err));
    }
    if (s_save_lock) xSemaphoreGive(s_save_lock);
    return err;
}

void zn_nvs_store_init(void)
{
    if (!s_save_lock) s_save_lock = xSemaphoreCreateMutex();

    /* Standard init dance: if the partition has no free pages or was written by a
     * newer NVS layout, erase it once and re-init. Anything else is fatal-checked. */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs needs erase (%s), reformatting", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

esp_err_t zn_settings_factory_erase(void)
{
    /* Wipes the WHOLE app namespace in one go rather than deleting known keys: every module that
     * persists anything (pump settings, the watering program and its budgets, the antenna choice,
     * display orientation, panel autostart, Wi-Fi credentials, the lifetime run counter) shares
     * this namespace, and a hand-maintained key list would silently miss the next module someone
     * adds. "Erase everything here" cannot rot; "erase these twelve keys" will.
     *
     * The event-log partition is deliberately NOT touched: it lives outside this namespace, holds
     * no credentials, and is the only record of WHY a device was reset — which is exactly the
     * question you have after finding one back at defaults. */
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "factory erase: cannot open '%s': %s", NVS_NS, esp_err_to_name(err));
        return err;
    }
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);      /* commit BEFORE the caller reboots us */
    nvs_close(h);
    if (err == ESP_OK) ESP_LOGW(TAG, "factory erase: '%s' namespace cleared", NVS_NS);
    else               ESP_LOGE(TAG, "factory erase failed: %s", esp_err_to_name(err));
    return err;
}

void zn_pump_settings_load(pump_settings_t *out)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t len = sizeof(s_settings);
        err = nvs_get_blob(h, CFG_KEY, &s_settings, &len);
        nvs_close(h);

        if (err == ESP_OK && len == sizeof(s_settings)) {
            ESP_LOGI(TAG, "settings loaded from nvs");
        } else {
            /* Missing key, or a size mismatch after a struct-layout change: rebuild
             * from defaults rather than trusting a partial/stale blob. */
            ESP_LOGW(TAG, "no valid stored settings (%s, %u B) -> defaults",
                     esp_err_to_name(err), (unsigned)len);
            load_defaults();
        }
    } else {
        /* Namespace never created (first boot) or open failed -> defaults. */
        ESP_LOGW(TAG, "nvs_open(ro) failed (%s) -> defaults", esp_err_to_name(err));
        load_defaults();
    }

    if (out) {
        *out = s_settings;
    }
}

void zn_pump_settings_save(const pump_settings_t *s)
{
    if (s) {
        s_settings = *s;
    }
    persist();
}

void zn_pump_settings_save_field(void)
{
    persist();
}
