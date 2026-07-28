/*
 * ota_guard.c — the health gate that confirms (or lets the bootloader revert) a new image.
 * See ota_guard.h for why this is not just a call to esp_ota_mark_app_valid_cancel_rollback().
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "ota_guard.h"

#include "pp_internal.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"

#include "pump_control.h"
#include "zigbee_device.h"
#include "event_log.h"

static const char *TAG = "ota_guard";

#if CONFIG_PLANT_PUMP_ENABLE_OTA

#define CHECK_PERIOD_US   (5 * 1000000ULL)

static esp_timer_handle_t s_timer;

static void confirm(uint16_t why, const char *reason)
{
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err != ESP_OK) {
        /* Nothing useful left to do: the image is running either way, and the next reboot
         * decides. Log loudly so the reason is in the serial trace. */
        ESP_LOGE(TAG, "could not confirm the image: %s", esp_err_to_name(err));
        return;
    }
    pp_event_log_add(EVT_OTA, why);
    ESP_LOGW(TAG, "image confirmed (%s) — rollback cancelled", reason);
    if (s_timer) esp_timer_stop(s_timer);
}

static void gate_cb(void *arg)
{
    (void)arg;
    const uint32_t up_s = (uint32_t)(esp_timer_get_time() / 1000000);

    /* The pump must be parked. A new image whose first act is to latch the pump on is
     * exactly what rollback exists for, so this condition never gets a fallback. */
    if (pp_pump_is_on()) {
        ESP_LOGW(TAG, "not confirming: the pump is running (%lus up)", (unsigned long)up_s);
        return;
    }
    if (up_s >= CONFIG_PLANT_PUMP_OTA_CONFIRM_DELAY_S && pp_zigbee_is_joined()) {
        confirm(PP_OTA_EVT_CONFIRMED, "healthy and joined");
        return;
    }
    if (up_s >= CONFIG_PLANT_PUMP_OTA_CONFIRM_FALLBACK_S) {
        /* Deliberate: an unreachable coordinator is not the image's fault. */
        confirm(PP_OTA_EVT_UNCONFIRMED, "fallback timer, never joined");
        return;
    }
    ESP_LOGI(TAG, "pending verify: %lus up, joined=%d", (unsigned long)up_s,
             (int)pp_zigbee_is_joined());
}

esp_err_t pp_ota_guard_start(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_VALID;

    if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK) {
        ESP_LOGD(TAG, "no OTA state for the running partition — nothing to confirm");
        return ESP_OK;
    }
    if (st != ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "running %s, state %d — already valid, gate not needed",
                 run->label, (int)st);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "running %s in PENDING_VERIFY — the gate decides whether it stays",
             run->label);
    const esp_timer_create_args_t args = {.callback = gate_cb, .name = "ota_gate"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_timer), TAG, "gate timer");
    return esp_timer_start_periodic(s_timer, CHECK_PERIOD_US);
}

#else  /* !CONFIG_PLANT_PUMP_ENABLE_OTA */

esp_err_t pp_ota_guard_start(void) { return ESP_OK; }

#endif

/* ---- module descriptor (v2 registry): carries the mark_app_valid gate + confirm-on-arm-failure
 *      fallback that used to live in plant_pump_start. ---- */
#include "pp_module.h"
#include "pp_internal.h"
#include "esp_ota_ops.h"
#include "esp_log.h"
static esp_err_t ota_guard_mod_start(void)
{
    const plant_pump_config_t *c = pp_app_cfg();
    if (!c->mark_app_valid) return ESP_OK;
    esp_err_t e = pp_ota_guard_start();
    if (e != ESP_OK) {
        ESP_LOGE("ota_guard", "gate failed to arm (%s) — confirming the image directly",
                 esp_err_to_name(e));
        esp_ota_mark_app_valid_cancel_rollback();
    }
    return e;
}
const pp_module_t pp_mod_ota_guard = { .name = "ota_guard", .start = ota_guard_mod_start };
