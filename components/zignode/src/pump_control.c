/*
 * pump_control.c — the single, safety-owning choke-point for the pump.
 * See docs/DESIGN.md §2. Clean-room implementation (no third-party code).
 *
 * Concurrency contract: the recursive mutex s_lock protects the state below, but the
 * registered state callback is NEVER invoked while s_lock is held. Each mutator takes
 * the lock, mutates, snapshots {on,flags,cb}, RELEASES the lock, then fires the callback.
 * The callback path reaches into the Zigbee stack (esp_zb_lock_acquire); firing it under
 * s_lock would invert lock order against the Zigbee task (which takes s_lock via zn_pump_set
 * while holding the esp_zb lock) and could deadlock with the pump physically ON.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "pump_control.h"
#include "board.h"
#include "app_config.h"
#include "zn_internal.h"
#include "nvs.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "pump";

static SemaphoreHandle_t   s_lock;
static esp_timer_handle_t  s_maxrun_timer;

static pump_mode_t s_mode          = DEFAULT_PUMP_MODE;
static bool        s_on            = false;
static bool        s_run_permitted = true;
static bool        s_inhibited     = false;          /* maintenance lock (OTA download)  */
static const char *s_inhibit_why   = NULL;
static uint16_t    s_max_runtime_s = DEFAULT_MAX_RUNTIME_S;
static uint16_t    s_min_off_time  = DEFAULT_MIN_OFF_TIME_S;
static uint8_t     s_flags         = 0;
static int64_t     s_on_since_us   = 0;   /* start of the ARMED segment (moves on a re-arm) */
static int64_t     s_run_start_us  = 0;   /* the OFF->ON itself; never moved while ON       */
static int64_t     s_off_since_us  = 0;   /* 0 = never yet turned off (no cooldown) */
static uint16_t    s_run_limit_s   = 0;   /* effective hard cap for the current run  */
static pump_state_cb_t s_cb        = NULL;
static pump_src_t  s_src           = PUMP_SRC_NONE;  /* who owns the current run */
static uint32_t    s_run_seq       = 0;              /* ++ on every OFF->ON      */
static uint32_t    s_total_run_s   = 0;              /* lifetime, persisted      */
static uint32_t    s_day_all_s     = 0;              /* today, ALL sources, RAM  */

#define LOCK()   xSemaphoreTakeRecursive(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGiveRecursive(s_lock)

/* ---- helpers (assume the lock is held) ---- */

static uint16_t effective_cap_s(void)
{
    uint16_t cap = s_max_runtime_s ? s_max_runtime_s : HARD_MAX_RUNTIME_CEILING_S;
    if (cap > HARD_MAX_RUNTIME_CEILING_S) cap = HARD_MAX_RUNTIME_CEILING_S;
    return cap;
}

/* Drive the physical pins for a logical on/off in the CURRENT mode, always parking
 * the inactive mode's pin at its OFF level. This is the only place pins are driven. */
static void drive_pins(bool on)
{
    const zn_board_t *b = zn_board();
    switch (s_mode) {
    case PUMP_MODE_RELAY:
        gpio_set_level(b->pump_transistor, TRANSISTOR_OFF_LEVEL);               /* park FET off    */
        gpio_set_level(b->pump_relay, on ? RELAY_ON_LEVEL : RELAY_OFF_LEVEL);   /* active-low       */
        break;
    case PUMP_MODE_TRANSISTOR:
        gpio_set_level(b->pump_relay, RELAY_OFF_LEVEL);                          /* park relay off   */
        gpio_set_level(b->pump_transistor, on ? TRANSISTOR_ON_LEVEL : TRANSISTOR_OFF_LEVEL); /* active-high */
        break;
    case PUMP_MODE_BOTH:
    default:
        /* Universal: drive BOTH drivers together. Whichever one is physically wired to the
         * pump actuates it; the other simply has nothing connected. Both are still mutually
         * consistent (both ON or both OFF) — there is never a live/parked split here. */
        gpio_set_level(b->pump_relay, on ? RELAY_ON_LEVEL : RELAY_OFF_LEVEL);
        gpio_set_level(b->pump_transistor, on ? TRANSISTOR_ON_LEVEL : TRANSISTOR_OFF_LEVEL);
        break;
    }
}

/* Human-readable mode name for logs. */
static const char *mode_name(pump_mode_t m)
{
    return m == PUMP_MODE_RELAY ? "relay(G2)" : m == PUMP_MODE_TRANSISTOR ? "transistor(G1)" : "both(G1+G2)";
}

/* Arm the hard max-runtime watchdog. On failure, FAIL SAFE: kill the pump rather than
 * leave it running unwatched. Returns ESP_OK only if the pump is on AND the timer armed. */
static esp_err_t arm_watchdog_locked(void)
{
    esp_timer_stop(s_maxrun_timer);
    esp_err_t err = esp_timer_start_once(s_maxrun_timer, (uint64_t)s_run_limit_s * 1000000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "failed to arm max-runtime watchdog (%s) — forcing OFF", esp_err_to_name(err));
        drive_pins(false);
        s_on = false;
        s_run_limit_s = 0;
        s_flags &= ~PUMP_FLAG_PUMPING;
    }
    return err;
}

/* The two refusals that are about the plant and the device rather than about rate-limiting the
 * motor. Factored out of set_locked() because zn_pump_run_for() must apply them to EXTENDING a
 * live run as well as to starting one: both are asserted by things that happen mid-run (an OTA
 * download, the moisture sensor going open-circuit), and an extension that skipped them would
 * water straight through a maintenance lock. */
static esp_err_t hard_gates_locked(const char *what)
{
    /* maintenance lock (OTA in progress) — outranks everything, manual included */
    if (s_inhibited) {
        s_flags |= PUMP_FLAG_INHIBITED;
        ESP_LOGW(TAG, "%s refused: locked for %s", what,
                 s_inhibit_why ? s_inhibit_why : "maintenance");
        return ESP_ERR_INVALID_STATE;
    }
    /* dry-run / water-available gate (always enforced — never pump dry) */
    if (!s_run_permitted) {
        s_flags |= PUMP_FLAG_DRYRUN_BLOCK;
        ESP_LOGW(TAG, "%s refused: run not permitted (dry-run gate)", what);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t set_locked(bool on, bool ignore_cooldown)
{
    const int64_t now = esp_timer_get_time();

    if (on) {
        if (s_on) return ESP_OK;                       /* already running — keep the armed timer */

        esp_err_t gate = hard_gates_locked("start");
        if (gate != ESP_OK) return gate;
        /* min-off cooldown: protects the motor/relay from rapid AUTO cycling. Deliberate
         * MANUAL control (button / HA, via zn_pump_set) passes ignore_cooldown so a user can
         * freely toggle ON->OFF->ON without waiting out min_off_time. (skip if never ran yet) */
        if (!ignore_cooldown && s_off_since_us != 0 &&
            (now - s_off_since_us) < (int64_t)s_min_off_time * 1000000LL) {
            s_flags |= PUMP_FLAG_COOLDOWN;
            ESP_LOGW(TAG, "start refused: min-off cooldown active");
            return ESP_ERR_INVALID_STATE;
        }

        /* commit ON */
        s_flags &= ~(PUMP_FLAG_COOLDOWN | PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_MAXRUN_TRIPPED);
        s_flags |= PUMP_FLAG_PUMPING;
        s_on = true;
        s_run_seq++;                 /* pin this run for the engine's ownership check */
        s_on_since_us = now;
        s_run_start_us = now;        /* the one stamp a re-arm may not touch (see run_for) */
        if (s_run_limit_s == 0) s_run_limit_s = effective_cap_s();
        drive_pins(true);

        esp_err_t err = arm_watchdog_locked();         /* fails safe (drives OFF) on error */
        if (err != ESP_OK) return err;
        ESP_LOGI(TAG, "pump ON (mode=%s, cap=%us)", mode_name(s_mode), (unsigned)s_run_limit_s);
    } else {
        esp_timer_stop(s_maxrun_timer);
        drive_pins(false);
        if (s_on) {
            s_off_since_us = now;
            /* Lifetime pump-seconds. Written on every OFF rather than periodically: a pump
             * cycles a handful of times a day, so the NVS wear is nothing, and a counter that
             * loses the last run on a power cut is a counter nobody trusts. Measured from the
             * OFF->ON and not from s_on_since_us, which zn_pump_run_for() moves on a re-arm:
             * from there it would book only the final segment of every re-timed run. */
            const uint32_t ran = (uint32_t)((now - s_run_start_us) / 1000000LL);
            if (ran > 0 && ran < 86400u) {           /* ignore a nonsense clock */
                s_total_run_s += ran;
                /* Pump-seconds today from EVERY source, manual included. Kept separate from the
                 * engine's day_run_s, which counts automation only because it backs the daily
                 * safety budget — a few manual doses must not eat the allowance that scheduled
                 * watering depends on. This one exists purely so "today" on the display means
                 * what a human reads it to mean; it is RAM-only and resets with the engine's day
                 * window (zn_pump_reset_day_total). */
                s_day_all_s += ran;
                nvs_handle_t h;
                if (nvs_open("plantpump", NVS_READWRITE, &h) == ESP_OK) {
                    nvs_set_u32(h, "run_total", s_total_run_s);
                    nvs_commit(h);
                    nvs_close(h);
                }
            }
        }
        s_on = false;
        s_src = PUMP_SRC_NONE;
        s_run_limit_s = 0;
        s_flags &= ~PUMP_FLAG_PUMPING;
        ESP_LOGI(TAG, "pump OFF");
    }
    return ESP_OK;
}

/* esp_timer callback (runs in the esp_timer task — may take the mutex). */
static void maxrun_cb(void *arg)
{
    (void)arg;
    bool fire = false, on = false;
    uint8_t fl = 0;
    pump_state_cb_t cb = NULL;

    LOCK();
    if (s_on) {
        ESP_LOGW(TAG, "MAX-RUNTIME cutoff (%us) — forcing OFF", (unsigned)s_run_limit_s);
        set_locked(false, false);
        s_flags |= PUMP_FLAG_MAXRUN_TRIPPED;
        on = s_on; fl = s_flags; cb = s_cb; fire = true;
    }
    UNLOCK();

    if (fire && cb) cb(on, fl);   /* fired OUTSIDE the lock (see file header) */
}

/* ---- public API ---- */

esp_err_t zn_pump_control_init(void)
{
    const zn_board_t *b = zn_board();
    {   /* lifetime counter survives reboots; absent on a fresh device */
        nvs_handle_t h;
        if (nvs_open("plantpump", NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u32(h, "run_total", &s_total_run_s) != ESP_OK) s_total_run_s = 0;
            nvs_close(h);
        }
    }
    if (s_lock) return ESP_OK;   /* idempotent */

    /* NOTE: the real boot-safe guarantee is the external pull-up on G2 and pull-down
     * on G1 (docs/DESIGN.md §1) that hold the pump OFF during the pre-firmware Hi-Z
     * window. Here we set the output latch to OFF *before* enabling the drivers so
     * the pin never transiently drives the active level while coming up. */
    gpio_set_level(b->pump_relay, RELAY_OFF_LEVEL);
    gpio_set_level(b->pump_transistor, TRANSISTOR_OFF_LEVEL);

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << b->pump_relay) | (1ULL << b->pump_transistor),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    /* re-assert OFF now that both pins are outputs */
    gpio_set_level(b->pump_relay, RELAY_OFF_LEVEL);
    gpio_set_level(b->pump_transistor, TRANSISTOR_OFF_LEVEL);

    s_lock = xSemaphoreCreateRecursiveMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    const esp_timer_create_args_t targs = {
        .callback = maxrun_cb, .name = "pump_maxrun", .dispatch_method = ESP_TIMER_TASK,
    };
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_maxrun_timer));

    s_on = false;
    s_flags = 0;
    ESP_LOGI(TAG, "init: boot-safe OFF (relay=G%d active-low, transistor=G%d active-high)",
             b->pump_relay, b->pump_transistor);
    return ESP_OK;
}

esp_err_t zn_pump_set_mode(pump_mode_t mode)
{
    bool on; uint8_t fl; pump_state_cb_t cb; bool changed = false;

    LOCK();
    if (mode != s_mode) {
        set_locked(false, false);       /* force BOTH pins OFF before switching driver */
        s_mode = mode;
        drive_pins(false);       /* park the newly-selected mode's pins at OFF */
        ESP_LOGI(TAG, "mode -> %s", mode_name(mode));
        changed = true;
    }
    on = s_on; fl = s_flags; cb = s_cb;
    UNLOCK();

    if (changed && cb) cb(on, fl);
    return ESP_OK;
}

pump_mode_t zn_pump_get_mode(void)
{
    LOCK(); pump_mode_t m = s_mode; UNLOCK();
    return m;
}

esp_err_t zn_pump_set(bool on_req)
{
    bool on; uint8_t fl; pump_state_cb_t cb;

    LOCK();
    if (on_req) s_run_limit_s = 0;   /* untimed -> cap = effective max runtime */
    if (on_req) s_src = PUMP_SRC_MANUAL;
    esp_err_t r = set_locked(on_req, true);   /* manual: bypass min-off cooldown */
    on = s_on; fl = s_flags; cb = s_cb;
    UNLOCK();

    if (cb) cb(on, fl);
    return r;
}

esp_err_t zn_pump_run_for(uint16_t run_s, bool manual)
{
    bool on; uint8_t fl; pump_state_cb_t cb;
    esp_err_t r;

    LOCK();
    const uint16_t cap = effective_cap_s();
    uint16_t want = (run_s == 0 || run_s > cap) ? cap : run_s;

    if (s_on) {
        /* Re-timing a live run, not starting one. The cutoff is re-armed from now, so the budget
         * it may consume is what is LEFT of the cap since the OFF->ON — arming a full cap again
         * is how a command repeated faster than it expires kept the pump on past
         * HARD_MAX_RUNTIME_CEILING_S indefinitely: a stuck panel poll, or the ASR unit hearing
         * "turn on" every second off a television, with nobody in the room aware it had started.
         * The gates are re-tested here for the same reason set_locked() tests them — the header
         * promises the inhibit and the dry-run gate apply to this call, and both are asserted by
         * events that happen mid-run. */
        r = hard_gates_locked("extend");
        if (r == ESP_OK) {
            const int64_t now  = esp_timer_get_time();
            const int64_t left = (int64_t)cap - (now - s_run_start_us) / 1000000LL;
            if (left <= 0) {
                /* The watchdog should have fired already; only a starved timer task gets here.
                 * Fail the same way it would rather than hand out a fresh run. */
                ESP_LOGW(TAG, "extend refused: %us cap already spent — forcing OFF", (unsigned)cap);
                set_locked(false, false);
                s_flags |= PUMP_FLAG_MAXRUN_TRIPPED;
                r = ESP_ERR_INVALID_STATE;
            } else {
                if (want > left) want = (uint16_t)left;
                s_run_limit_s = want;
                s_src = manual ? PUMP_SRC_MANUAL : PUMP_SRC_AUTO;
                s_on_since_us = now;
                r = arm_watchdog_locked();
            }
        }
    } else {
        /* A human dose bypasses the min-off cooldown exactly like the ON button; an automatic
         * pulse keeps it so the engine cannot rapid-cycle the motor. */
        s_run_limit_s = want;
        s_src = manual ? PUMP_SRC_MANUAL : PUMP_SRC_AUTO;
        r = set_locked(true, manual);
    }
    on = s_on; fl = s_flags; cb = s_cb;
    UNLOCK();

    if (cb) cb(on, fl);
    return r;
}

bool zn_pump_is_on(void)
{
    LOCK(); bool on = s_on; UNLOCK();
    return on;
}

void zn_pump_set_max_runtime_s(uint16_t s)
{
    LOCK();
    if (s > HARD_MAX_RUNTIME_CEILING_S) s = HARD_MAX_RUNTIME_CEILING_S;
    s_max_runtime_s = s;
    UNLOCK();
}

uint16_t zn_pump_get_max_runtime_s(void)
{
    LOCK(); uint16_t s = s_max_runtime_s; UNLOCK();
    return s;
}

void zn_pump_set_min_off_time_s(uint16_t s)
{
    LOCK(); s_min_off_time = s; UNLOCK();
}

uint16_t zn_pump_remaining_s(void)
{
    LOCK();
    uint16_t rem = 0;
    if (s_on) {
        int64_t elapsed = (esp_timer_get_time() - s_on_since_us) / 1000000LL;
        if (elapsed < s_run_limit_s) rem = (uint16_t)(s_run_limit_s - elapsed);
    }
    UNLOCK();
    return rem;
}

uint16_t zn_pump_elapsed_s(void)
{
    LOCK();
    uint16_t v = s_on ? (uint16_t)((esp_timer_get_time() - s_on_since_us) / 1000000LL) : 0;
    UNLOCK();
    return v;
}

uint32_t zn_pump_total_run_s(void)
{
    LOCK(); uint32_t v = s_total_run_s; UNLOCK();
    return v;
}

uint32_t zn_pump_today_all_s(void)
{
    LOCK(); uint32_t v = s_day_all_s; UNLOCK();
    return v;
}

void zn_pump_reset_day_total(void)
{
    LOCK(); s_day_all_s = 0; UNLOCK();
}

uint8_t zn_pump_status_flags(void)
{
    LOCK(); uint8_t f = s_flags; UNLOCK();
    return f;
}

void zn_pump_set_run_permitted(bool permitted, bool force_off)
{
    bool on = false; uint8_t fl = 0; pump_state_cb_t cb = NULL; bool fire = false;

    LOCK();
    s_run_permitted = permitted;
    if (!permitted) {
        /* In this firmware the only source of "not permitted" is a moisture-sensor
         * fault (scheduler dry-run gate), so surface both the block and the fault bit. */
        s_flags |= (PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_SENSOR_FAULT);
        if (force_off && s_on) {
            set_locked(false, false);
            on = s_on; fl = s_flags; cb = s_cb; fire = true;
        }
    } else {
        s_flags &= ~(PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_SENSOR_FAULT);
    }
    UNLOCK();

    if (fire && cb) cb(on, fl);
}

void zn_pump_inhibit(bool inhibit, const char *why)
{
    bool on = false; uint8_t fl = 0; pump_state_cb_t cb = NULL;

    LOCK();
    bool changed  = (s_inhibited != inhibit);
    s_inhibited   = inhibit;
    s_inhibit_why = inhibit ? why : NULL;
    if (inhibit) s_flags |= PUMP_FLAG_INHIBITED;
    else         s_flags &= ~PUMP_FLAG_INHIBITED;
    on = s_on; fl = s_flags; cb = s_cb;
    UNLOCK();

    /* Unlocking is intentionally idempotent — both the error path and the coordinator's abort
     * release the lock — so only report when it actually changed. Reporting matters: without
     * it, status_flags in Home Assistant reads 0 for the whole download, because the flags are
     * only pushed on an ON/OFF transition and a lock is neither. */
    if (changed) {
        ESP_LOGW(TAG, "%s for %s", inhibit ? "locked" : "unlocked", why ? why : "maintenance");
        if (cb) cb(on, fl);
    }
}

bool zn_pump_is_inhibited(void)
{
    LOCK(); bool v = s_inhibited; UNLOCK();
    return v;
}

void zn_pump_register_state_cb(pump_state_cb_t cb)
{
    LOCK(); s_cb = cb; UNLOCK();
}

pump_src_t zn_pump_run_source(void)
{
    LOCK(); pump_src_t s = s_on ? s_src : PUMP_SRC_NONE; UNLOCK();
    return s;
}

uint32_t zn_pump_run_seq(void)
{
    LOCK(); uint32_t q = s_run_seq; UNLOCK();
    return q;
}
