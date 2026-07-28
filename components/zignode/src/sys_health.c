/*
 * sys_health.c — see sys_health.h. Everything here must stay non-blocking.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "sys_health.h"

#include "zn_internal.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/temperature_sensor.h"

static const char *TAG = "health";

static temperature_sensor_handle_t s_temp;

esp_err_t zn_health_init(void)
{
    /* Range chosen for a pump on a windowsill, not a lab: wider ranges cost accuracy. */
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    esp_err_t err = temperature_sensor_install(&cfg, &s_temp);
    if (err != ESP_OK) { s_temp = NULL; ESP_LOGW(TAG, "no temperature sensor: %s", esp_err_to_name(err)); return err; }
    err = temperature_sensor_enable(s_temp);
    if (err != ESP_OK) { ESP_LOGW(TAG, "temperature enable: %s", esp_err_to_name(err)); return err; }
    ESP_LOGI(TAG, "on-die temperature sensor ready");
    return ESP_OK;
}

bool zn_health_temp_dc(int16_t *deci_celsius)
{
    if (!s_temp) return false;
    float c = 0;
    if (temperature_sensor_get_celsius(s_temp, &c) != ESP_OK) return false;
    if (deci_celsius) *deci_celsius = (int16_t)(c * 10.0f);
    return true;
}

uint8_t zn_health_cpu_pct(void)
{
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    /* ulTaskGetIdleRunTimePercent() is cumulative since boot, which is what we want here: a
     * pump that has been quietly idle for a week should read low, not jitter with each poll. */
    uint32_t idle = ulTaskGetIdleRunTimePercent();
    if (idle > 100) idle = 100;
    return (uint8_t)(100u - idle);
#else
    return 255;
#endif
}

void zn_health_heap(uint32_t *total, uint32_t *free_b, uint32_t *min_free, uint32_t *largest)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_DEFAULT);
    if (total)    *total    = (uint32_t)(info.total_free_bytes + info.total_allocated_bytes);
    if (free_b)   *free_b   = (uint32_t)info.total_free_bytes;
    if (min_free) *min_free = (uint32_t)info.minimum_free_bytes;
    if (largest)  *largest  = (uint32_t)info.largest_free_block;
}

/* ---- module descriptor (v2 registry) ---- */
#include "zn_module.h"
const zn_module_t zn_mod_health = { .name = "health", .start = zn_health_init };
