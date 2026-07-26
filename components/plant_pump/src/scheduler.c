/*
 * scheduler.c — interval-based auto-watering, gated by moisture + all pump safety.
 *
 * One periodic FreeRTOS task. Every tick it ALWAYS:
 *   1. reads the soil moisture and reports it over Zigbee (EP13),
 *   2. applies the dry-run gate — a moisture fault while the sensor is enabled is
 *      treated as "unsafe, do not run" (fail-safe: force the pump OFF and block starts).
 * Then, only when auto-watering is enabled, it runs the interval control loop:
 *   at most once per interval_s, if the sensor is disabled OR soil < dry_threshold,
 *   it starts a pulse via pp_pump_run_for(); while that pulse is active it stops early
 *   once soil > wet_threshold (hysteresis).
 *
 * The pump is NEVER driven directly here — every activation goes through
 * pp_pump_run_for()/pp_pump_set(), which own max-runtime, min-off cooldown and the dry-run
 * gate. No RTC on this board, so this is interval-only; wall-clock scheduling lives
 * in Home Assistant (docs/home-assistant/). Clean-room implementation.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "scheduler.h"
#include "app_config.h"
#include "pump_control.h"
#include "moisture.h"
#include "pp_notify.h"

#include "sdkconfig.h"
#include "pp_internal.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG = "sched";

/* "Every few seconds" per DESIGN — fast enough for responsive dry-run gating and
 * wet-hysteresis, slow enough to be cheap. Auto-watering cadence is interval_s, which
 * is a multiple of this and enforced independently below. */
#define SCHED_TICK_MS   5000

/* ---- state ----
 * s_lock guards ONLY the small config/flag scalars below. It is NEVER held across a
 * pump_* call or a cb fire: pump_control invokes its own state cb while holding the
 * pump lock (which reaches back here via pp_scheduler_is_enabled()), so holding the
 * scheduler lock around a pump call would invert lock order and could deadlock.
 * The tick task is the SOLE writer of s_watering / s_last_run_us. */
static SemaphoreHandle_t s_lock;

static bool     s_enabled       = DEFAULT_AUTO_ENABLED;
static uint32_t s_interval_s    = DEFAULT_AUTO_INTERVAL_S;
static uint16_t s_duration_s    = DEFAULT_AUTO_DURATION_S;
static uint8_t  s_dry_threshold = DEFAULT_DRY_THRESHOLD_PCT;
static uint8_t  s_wet_threshold = DEFAULT_WET_THRESHOLD_PCT;

static bool     s_watering      = false;   /* a pulse WE started is in progress */
static int64_t  s_last_run_us   = 0;       /* 0 = interval clock unarmed (eval now) */

static scheduler_state_cb_t s_cb = NULL;

#define LOCK()   xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

/* Read the sensor (does nothing when moisture support is compiled out or the sensor is
 * runtime-disabled). Returns 0..100 %, or -1 when disabled/faulted. *enabled reflects
 * the runtime master enable; *ok reflects whether the latest read was valid + in range. */
static int read_moisture(bool *enabled, bool *ok)
{
    int pct = -1;
    *enabled = false;
    *ok = false;
#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE
    if (pp_moisture_is_enabled()) {
        *enabled = true;
        pct = pp_moisture_read_percent();   /* -1 on fault */
        *ok  = pp_moisture_ok();            /* reflects the read just taken */
    }
#endif
    return pct;
}

/* One control cycle. All pump interaction and cb firing happen with NO scheduler lock
 * held (see the lock note above). */
static void tick(void)
{
    /* snapshot config atomically, then let go of the lock */
    LOCK();
    const bool     enabled    = s_enabled;
    const uint32_t interval_s = s_interval_s;
    const uint16_t duration_s = s_duration_s;
    const uint8_t  dry_th     = s_dry_threshold;
    const uint8_t  wet_th     = s_wet_threshold;
    const bool     watering   = s_watering;
    const int64_t  last_run   = s_last_run_us;
    scheduler_state_cb_t cb   = s_cb;
    UNLOCK();

    /* ---- ALWAYS: read + report moisture ---- */
    bool m_enabled, m_ok;
    const int pct = read_moisture(&m_enabled, &m_ok);
    pp_notify_moisture(pct);   /* no-op for pct < 0 or before the stack is up */

    /* ---- ALWAYS: dry-run gate (fail-safe: a fault means "do not run") ---- */
    if (m_enabled && !m_ok) {
        pp_pump_set_run_permitted(false, true);   /* fault -> block starts + force OFF */
    } else {
        pp_pump_set_run_permitted(true, false);
    }

    /* ---- auto-watering control loop ---- */
    bool    new_watering = watering;
    int64_t new_last_run = last_run;

    /* Track an in-progress pulse regardless of the enabled flag, so that disabling
     * mid-pulse still fires the "left watering" cb once the pump goes off. */
    if (watering) {
        if (!pp_pump_is_on()) {
            new_watering = false;                 /* pulse finished (timed/max-runtime/other) */
        } else if (m_enabled && pct >= 0 && pct > wet_th) {
            pp_pump_set(false);                      /* reached target moisture -> stop early */
            new_watering = false;
            ESP_LOGI(TAG, "auto-water: wet (%d%% > %u%%) -> stop", pct, (unsigned)wet_th);
        }
    }

    /* Start a new pulse only when enabled, not already in a pulse, and the pump is
     * otherwise idle (never fight a manual/Zigbee-commanded run). */
    if (enabled && !watering && !pp_pump_is_on()) {
        const int64_t now = esp_timer_get_time();
        const bool interval_due = (last_run == 0) ||
            (now - last_run) >= (int64_t)interval_s * 1000000LL;

        if (interval_due) {
            /* Re-evaluate cadence: arm the interval clock now, whether or not we water,
             * so a "not dry yet" interval still waits a full interval before re-checking. */
            new_last_run = now;

            const bool dry = !m_enabled || (pct >= 0 && pct < dry_th);
            if (dry) {
                esp_err_t r = pp_pump_run_for(duration_s);   /* enforces max-runtime/min-off/dry-run */
                if (r == ESP_OK) {
                    new_watering = true;
                    ESP_LOGI(TAG, "auto-water: start pulse %us (soil=%d%%, dry<%u%%)",
                             (unsigned)duration_s, pct, (unsigned)dry_th);
                } else {
                    ESP_LOGW(TAG, "auto-water: start blocked (%s) — will retry next interval",
                             esp_err_to_name(r));
                }
            }
        }
    }

    /* commit the tick's state changes (single-writer, but keep the read model coherent) */
    LOCK();
    s_watering    = new_watering;
    s_last_run_us = new_last_run;
    UNLOCK();

    /* fire the LED hint cb on the watering edge, outside the lock */
    if (cb && new_watering != watering) {
        cb(new_watering);
    }
}

static void scheduler_task(void *arg)
{
    (void)arg;
    const TickType_t period = pdMS_TO_TICKS(SCHED_TICK_MS);
    TickType_t last_wake = xTaskGetTickCount();
    for (;;) {
        tick();
        vTaskDelayUntil(&last_wake, period);
    }
}

/* ---- public API ---- */

esp_err_t pp_scheduler_init(void)
{
    if (s_lock) return ESP_OK;   /* idempotent */

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    /* Priority below the Zigbee stack task (5); ample stack for the moisture ADC +
     * Zigbee report path this task calls into. */
    if (xTaskCreate(scheduler_task, "sched", 4096, NULL, 4, NULL) != pdPASS) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "init: tick=%dms (auto-water is interval-based; wall-clock is HA's job)",
             SCHED_TICK_MS);
    return ESP_OK;
}

void pp_scheduler_set_enabled(bool en)
{
    LOCK(); s_enabled = en; UNLOCK();
    ESP_LOGI(TAG, "auto-water %s", en ? "ENABLED" : "disabled");
}

bool pp_scheduler_is_enabled(void)
{
    LOCK(); bool en = s_enabled; UNLOCK();
    return en;
}

void pp_scheduler_set_interval_s(uint32_t s)
{
    LOCK(); s_interval_s = s; UNLOCK();
}

void pp_scheduler_set_duration_s(uint16_t s)
{
    LOCK(); s_duration_s = s; UNLOCK();
}

void pp_scheduler_set_thresholds(uint8_t dry_pct, uint8_t wet_pct)
{
    LOCK();
    s_dry_threshold = dry_pct;
    s_wet_threshold = wet_pct;
    UNLOCK();
}

void pp_scheduler_register_state_cb(scheduler_state_cb_t cb)
{
    LOCK(); s_cb = cb; UNLOCK();
}
