/*
 * event_log.c — bounded wear-safe persistent event ring. See event_log.h.
 * Clean-room implementation (no third-party code).
 *
 * Wear/fill safety by construction:
 *  - the ring has a FIXED capacity and wraps (oldest overwritten) -> never fills up;
 *  - flash writes are DEBOUNCED (at most ~once per FLUSH_DEBOUNCE) and land in a
 *    DEDICATED nvs partition with wear-levelling -> never wears the flash / settings out.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "event_log.h"
#include "sdkconfig.h"
#include "pp_internal.h"

#if CONFIG_PLANT_PUMP_ENABLE_EVENTLOG

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"       /* esp_reset_reason() */
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "evtlog";

#ifdef CONFIG_PLANT_PUMP_EVENTLOG_CAPACITY
#define CAP   CONFIG_PLANT_PUMP_EVENTLOG_CAPACITY
#else
#define CAP   256
#endif

#define EVT_PART          "evtlog"
#define EVT_NS            "evtlog"
#define EVT_KEY           "ring"
#define EVT_MAGIC         0x45564C31u          /* 'EVL1' */
#define FLUSH_DEBOUNCE_US (15ULL * 1000 * 1000) /* coalesce bursts; rate-limit flash */

typedef struct __attribute__((packed)) {
    uint32_t    magic;
    uint16_t    count;       /* number of valid records (0..CAP) */
    uint16_t    head;        /* next write slot                  */
    uint32_t    boot_count;
    event_rec_t rec[CAP];
} evt_blob_t;

static evt_blob_t         s_blob;
static evt_blob_t         s_flush_buf;         /* snapshot copied under lock, written unlocked */
static SemaphoreHandle_t  s_lock;
static esp_timer_handle_t s_flush_timer;
static bool               s_part_ok;

static const char *type_name(uint8_t t)
{
    switch (t) {
    case EVT_BOOT:          return "BOOT";
    case EVT_PUMP_ON:       return "PUMP_ON";
    case EVT_PUMP_OFF:      return "PUMP_OFF";
    case EVT_AUTO_START:    return "AUTO_START";
    case EVT_AUTO_STOP:     return "AUTO_STOP";
    case EVT_MODE_CHANGE:   return "MODE_CHANGE";
    case EVT_IR_SENT:       return "IR_SENT";
    case EVT_FACTORY_RESET: return "FACTORY_RESET";
    case EVT_FAULT:         return "FAULT";
    case EVT_OTA:           return "OTA";
    default:                return "?";
    }
}

/* Persist the ring. Snapshot under the lock, do the flash write unlocked. */
static void flush_now(void)
{
    if (!s_part_ok) return;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(&s_flush_buf, &s_blob, sizeof(s_flush_buf));
    xSemaphoreGive(s_lock);

    nvs_handle_t h;
    if (nvs_open_from_partition(EVT_PART, EVT_NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t e = nvs_set_blob(h, EVT_KEY, &s_flush_buf, sizeof(s_flush_buf));
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) ESP_LOGW(TAG, "flush failed: %s", esp_err_to_name(e));
}

static void flush_cb(void *arg) { (void)arg; flush_now(); }

esp_err_t pp_event_log_init(void)
{
    if (s_lock) return ESP_OK;   /* idempotent */

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    esp_err_t e = nvs_flash_init_partition(EVT_PART);
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase_partition(EVT_PART);
        e = nvs_flash_init_partition(EVT_PART);
    }
    s_part_ok = (e == ESP_OK);
    if (!s_part_ok) ESP_LOGW(TAG, "evtlog partition unavailable (%s) — RAM-only", esp_err_to_name(e));

    /* Load the persisted ring (fall back to an empty ring on miss / bad magic / size). */
    bool loaded = false;
    if (s_part_ok) {
        nvs_handle_t h;
        if (nvs_open_from_partition(EVT_PART, EVT_NS, NVS_READONLY, &h) == ESP_OK) {
            size_t len = sizeof(s_blob);
            if (nvs_get_blob(h, EVT_KEY, &s_blob, &len) == ESP_OK &&
                len == sizeof(s_blob) && s_blob.magic == EVT_MAGIC &&
                s_blob.count <= CAP && s_blob.head < CAP) {
                loaded = true;
            }
            nvs_close(h);
        }
    }
    if (!loaded) {
        memset(&s_blob, 0, sizeof(s_blob));
        s_blob.magic = EVT_MAGIC;
    }
    s_blob.boot_count++;

    const esp_timer_create_args_t ta = {
        .callback = flush_cb, .name = "evtlog_flush", .dispatch_method = ESP_TIMER_TASK,
    };
    esp_timer_create(&ta, &s_flush_timer);

    pp_event_log_add(EVT_BOOT, (uint16_t)esp_reset_reason());
    pp_event_log_dump();     /* history over the console on every boot */
    flush_now();          /* persist the boot marker right away */

    ESP_LOGI(TAG, "ready: cap=%d, stored=%u, boot#=%u", CAP, s_blob.count, (unsigned)s_blob.boot_count);
    return ESP_OK;
}

void pp_event_log_add(uint8_t type, uint16_t arg)
{
    if (!s_lock) return;   /* not initialised yet */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    event_rec_t *r = &s_blob.rec[s_blob.head];
    r->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    r->type     = type;
    r->boot     = (uint8_t)s_blob.boot_count;
    r->arg      = arg;
    s_blob.head = (uint16_t)((s_blob.head + 1) % CAP);
    if (s_blob.count < CAP) s_blob.count++;
    xSemaphoreGive(s_lock);

    /* Debounce the flash write: many quick events coalesce into one flush. */
    if (s_flush_timer) {
        esp_timer_stop(s_flush_timer);
        esp_timer_start_once(s_flush_timer, FLUSH_DEBOUNCE_US);
    }
}

uint16_t pp_event_log_count(void)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint16_t c = s_blob.count;
    xSemaphoreGive(s_lock);
    return c;
}

bool pp_event_log_get(uint16_t index, event_rec_t *out)
{
    if (!s_lock || !out) return false;
    bool ok = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (index < s_blob.count) {
        /* oldest is head when full, else slot 0 */
        uint16_t start = (s_blob.count == CAP) ? s_blob.head : 0;
        *out = s_blob.rec[(start + index) % CAP];
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

void pp_event_log_dump(void)
{
    uint16_t n = pp_event_log_count();
    ESP_LOGI(TAG, "======== event log: %u entr%s ========", n, n == 1 ? "y" : "ies");
    for (uint16_t i = 0; i < n; i++) {
        event_rec_t r;
        if (pp_event_log_get(i, &r)) {
            ESP_LOGI(TAG, "  [%3u] b%-3u +%6us  %-13s arg=%u",
                     i, r.boot, (unsigned)r.uptime_s, type_name(r.type), r.arg);
        }
    }
    ESP_LOGI(TAG, "======================================");
}

#else /* !CONFIG_PLANT_PUMP_ENABLE_EVENTLOG — no-op stubs so the project still links */

esp_err_t pp_event_log_init(void)                         { return ESP_OK; }
void      pp_event_log_add(uint8_t type, uint16_t arg)    { (void)type; (void)arg; }
uint16_t  pp_event_log_count(void)                        { return 0; }
bool      pp_event_log_get(uint16_t index, event_rec_t *o){ (void)index; (void)o; return false; }
void      pp_event_log_dump(void)                         { }

#endif /* CONFIG_PLANT_PUMP_ENABLE_EVENTLOG */

/* ---- module descriptor (common to the real log and the no-op stub) ----
 * pp_event_log_add() is a no-op when the log is disabled, so this on_event is safe either way. */
#include "pp_module.h"

static void evtlog_on_event(const pp_event_t *ev)
{
    if (ev->type == PP_EV_PUMP)
        pp_event_log_add(ev->pump.on ? EVT_PUMP_ON : EVT_PUMP_OFF, ev->pump.flags);
    else if (ev->type == PP_EV_SCHED)
        pp_event_log_add(ev->sched.watering ? EVT_AUTO_START : EVT_AUTO_STOP, 0);
}

const pp_module_t pp_mod_event_log = {
    .name = "event_log", .init = pp_event_log_init, .on_event = evtlog_on_event,
};
