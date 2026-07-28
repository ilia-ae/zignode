/*
 * watering_program.c — persistence + validation for the watering program.
 *
 * See watering_program.h for the design rules. This file deliberately contains no
 * decision-making: it stores, validates and hands out the program. The engine decides.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "sdkconfig.h"
#include "zn_internal.h"
#include "watering_program.h"
#include "app_config.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "wprog";

/* Same namespace as the pump settings (one nvs_open, one partition), separate key: the
 * legacy pump_settings_t blob keeps owning hardware/safety settings, untouched. */
#define WP_NVS_NS   "plantpump"
#define WP_NVS_KEY  "wprog"

/* A Zigbee attribute write runs in the stack task; never block it on flash. Coalesce
 * writes and flush shortly after the last edit — the same shape event_log.c uses. */
#define WP_FLUSH_DEBOUNCE_MS  2000

static zn_wp_program_t   s_prog;          /* the live program (guarded by s_lock)       */
static SemaphoreHandle_t s_lock;
static esp_timer_handle_t s_flush_timer;
static volatile uint32_t s_serial;        /* bumped on every accepted write             */
static volatile bool     s_dirty;
static zn_wp_change_cb_t s_change_cb;
static bool              s_inited;

#define LOCK()   do { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); } while (0)
#define UNLOCK() do { if (s_lock) xSemaphoreGive(s_lock); } while (0)

/* ---- helpers ---------------------------------------------------------------------- */

const char *zn_wp_err_str(zn_wp_err_t e)
{
    switch (e) {
    case ZN_WP_OK:                 return "ok";
    case ZN_WP_ERR_TOD_RANGE:      return "time-of-day out of range";
    case ZN_WP_ERR_NO_DAYS:        return "time-of-day trigger with no weekday selected";
    case ZN_WP_ERR_NO_PERIOD:      return "interval trigger with period 0";
    case ZN_WP_ERR_NO_PULSE:       return "watering action with pulse length 0";
    case ZN_WP_ERR_PULSES_RANGE:   return "soak max_pulses out of range";
    case ZN_WP_ERR_NO_HYSTERESIS:  return "stop threshold not above start threshold";
    case ZN_WP_ERR_NO_SOAK:        return "soak action with soak time 0";
    case ZN_WP_ERR_TRIGGER_RANGE:  return "unknown trigger";
    case ZN_WP_ERR_ACTION_RANGE:   return "unknown action";
    case ZN_WP_ERR_PROFILE_RANGE:  return "active profile out of range";
    case ZN_WP_ERR_SCALE_RANGE:    return "profile scale out of range";
    default:                       return "unknown error";
    }
}

/* CRC over everything preceding the crc32 field. */
static uint32_t wp_crc(const zn_wp_program_t *p)
{
    const size_t n = sizeof(*p) - sizeof(p->crc32);
    return esp_rom_crc32_le(0, (const uint8_t *)p, n);
}

void zn_wp_defaults(zn_wp_program_t *out)
{
    memset(out, 0, sizeof(*out));
    out->magic   = ZN_WP_MAGIC;
    out->version = ZN_WP_VERSION;
    out->size    = (uint16_t)sizeof(*out);

    /* Everything that could water is left at 0 == off. Only bounds get real values. */
    out->automation_enabled = 0;            /* the master switch is OFF                */
    out->active_profile     = 0;
    out->rule_count         = 0;
    out->flags              = 0;            /* fail-closed moisture, no cycle resume   */

    out->daily_budget_s     = 120;          /* deliberately small; raise consciously   */
    out->daily_max_runs     = 6;
    out->global_min_gap_min = 30;
    out->moist_max_age_min  = 180;          /* ~hourly sensors, 3x headroom            */

    out->fallback_enabled   = 0;            /* OFF                                     */
    out->fallback_rule      = ZN_WP_MAX_RULES - 1;
    out->fallback_after_min = 1440;         /* 24 h of HA silence                      */

    out->tz_offset_min      = 0;
    out->boot_grace_s       = 120;          /* never water in the first 2 min of a boot */

    for (int i = 0; i < ZN_WP_MAX_PROFILES; i++) {
        out->profile[i].scale_pct = 100;
    }
    for (int i = 0; i < ZN_WP_MAX_RULES; i++) {
        out->rule[i].tod_catchup_min = 30;
        out->rule[i].moist_stop_pct  = 100;  /* a soak can never "reach wet" by accident */
    }
    out->crc32 = wp_crc(out);
}

/* ---- validation ------------------------------------------------------------------- */

zn_wp_err_t zn_wp_validate_rule(const zn_wp_rule_t *r)
{
    /* "Off" is always a legal program. */
    if (!r->enabled || r->action == ZN_WP_ACT_NONE) return ZN_WP_OK;

    if (r->trigger > ZN_WP_TRIG_ON_DEMAND) return ZN_WP_ERR_TRIGGER_RANGE;
    if (r->action  > ZN_WP_ACT_SOAK)       return ZN_WP_ERR_ACTION_RANGE;

    if (r->pulse_s == 0) return ZN_WP_ERR_NO_PULSE;

    if (r->trigger == ZN_WP_TRIG_TIME_OF_DAY) {
        if (r->tod_min > 1439)  return ZN_WP_ERR_TOD_RANGE;
        if (r->dow_mask == 0)   return ZN_WP_ERR_NO_DAYS;
    }
    if (r->trigger == ZN_WP_TRIG_EVERY_N_MIN && r->every_min == 0) {
        return ZN_WP_ERR_NO_PERIOD;
    }
    if (r->cond_flags & ZN_WP_COND_TIME_WINDOW) {
        if (r->win_start_min > 1439 || r->win_end_min > 1439) return ZN_WP_ERR_TOD_RANGE;
    }
    if (r->action == ZN_WP_ACT_SOAK) {
        if (r->soak_s == 0) return ZN_WP_ERR_NO_SOAK;
        if (r->max_pulses == 0 || r->max_pulses > ZN_WP_MAX_PULSES_CEIL) {
            return ZN_WP_ERR_PULSES_RANGE;
        }
        /* A soak loop needs hysteresis or it oscillates around the threshold forever.
         * moist_stop_pct == 100 means "no wet target", which is fine (bounded by pulses). */
        if (r->moist_stop_pct != 100 && r->moist_stop_pct <= r->moist_below_pct) {
            return ZN_WP_ERR_NO_HYSTERESIS;
        }
    }
    return ZN_WP_OK;
}

zn_wp_err_t zn_wp_validate(const zn_wp_program_t *p, uint8_t *bad_rule)
{
    if (bad_rule) *bad_rule = 0xFF;
    if (p->active_profile >= ZN_WP_MAX_PROFILES) return ZN_WP_ERR_PROFILE_RANGE;
    for (int i = 0; i < ZN_WP_MAX_PROFILES; i++) {
        if (p->profile[i].scale_pct < 10 || p->profile[i].scale_pct > 250) {
            return ZN_WP_ERR_SCALE_RANGE;
        }
    }
    for (uint8_t i = 0; i < ZN_WP_MAX_RULES; i++) {
        zn_wp_err_t e = zn_wp_validate_rule(&p->rule[i]);
        if (e != ZN_WP_OK) {
            if (bad_rule) *bad_rule = i;
            return e;
        }
    }
    return ZN_WP_OK;
}

/* ---- persistence ------------------------------------------------------------------ */

static esp_err_t wp_persist_locked(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WP_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(rw) failed: %s", esp_err_to_name(err));
        return err;
    }
    s_prog.crc32 = wp_crc(&s_prog);
    err = nvs_set_blob(h, WP_NVS_KEY, &s_prog, sizeof(s_prog));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGE(TAG, "program save failed: %s", esp_err_to_name(err));
    return err;
}

static void wp_flush_cb(void *arg)
{
    (void)arg;
    LOCK();
    if (s_dirty) {
        if (wp_persist_locked() == ESP_OK) s_dirty = false;
    }
    UNLOCK();
}

esp_err_t zn_wp_flush(void)
{
    esp_err_t err = ESP_OK;
    if (s_flush_timer) esp_timer_stop(s_flush_timer);
    LOCK();
    if (s_dirty) {
        err = wp_persist_locked();
        if (err == ESP_OK) s_dirty = false;
    }
    UNLOCK();
    return err;
}

static void wp_mark_dirty_locked(void)
{
    s_dirty = true;
    s_serial++;
    if (s_flush_timer) {
        esp_timer_stop(s_flush_timer);   /* coalesce a burst of attribute writes */
        esp_timer_start_once(s_flush_timer, (uint64_t)WP_FLUSH_DEBOUNCE_MS * 1000ULL);
    }
}

/* ---- one-time migration ------------------------------------------------------------
 * Carry the legacy interval settings into rule 0 so the user can see their old numbers,
 * but leave the rule DISABLED and automation OFF. A device that was auto-watering before
 * the update therefore stops until the user re-enables it — the safe direction, and the
 * whole point of "everything off by default". Announced as a breaking change. */
static void wp_migrate_from_settings(const pump_settings_t *s)
{
    zn_wp_rule_t *r = &s_prog.rule[0];

    r->trigger      = ZN_WP_TRIG_EVERY_N_MIN;
    uint32_t mins   = s->auto_interval_s / 60u;
    if (mins == 0)      mins = 1;
    if (mins > 0xFFFFu) mins = 0xFFFFu;
    r->every_min    = (uint16_t)mins;
    r->action       = ZN_WP_ACT_PULSE;
    r->pulse_s      = s->auto_duration_s;
    r->profile_mask = 0x01;                    /* eligible in profile 0 (if enabled)   */
    r->flags        = ZN_WP_RF_LEGACY;

    if (s->moisture_enabled) {
        r->cond_flags      = ZN_WP_COND_MOIST_BELOW | ZN_WP_COND_MIN_GAP;
        r->moist_below_pct = s->dry_threshold_pct;
        r->moist_stop_pct  = s->wet_threshold_pct ? s->wet_threshold_pct : 100;
        r->min_gap_min     = (uint16_t)mins;
    }

    r->enabled                = 0;   /* explicitly NOT enabled */
    s_prog.automation_enabled = 0;   /* regardless of the legacy auto_enabled flag */
    s_prog.rule_count         = 1;

    ESP_LOGW(TAG, "migrated legacy interval settings into rule 0 (every %umin, %us pulse) "
                  "— left DISABLED. Enable it from HA, then turn Auto-water on.",
             (unsigned)r->every_min, (unsigned)r->pulse_s);
}

esp_err_t zn_wp_init(const pump_settings_t *legacy)
{
    if (s_inited) return ESP_OK;

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    const esp_timer_create_args_t targs = {
        .callback = wp_flush_cb, .name = "wprog_flush", .dispatch_method = ESP_TIMER_TASK,
    };
    esp_err_t terr = esp_timer_create(&targs, &s_flush_timer);
    if (terr != ESP_OK) {
        /* Without the timer we simply persist synchronously; never lose the program. */
        ESP_LOGW(TAG, "no flush timer (%s) — writes will be synchronous",
                 esp_err_to_name(terr));
        s_flush_timer = NULL;
    }

    zn_wp_defaults(&s_prog);

    nvs_handle_t h;
    size_t len = sizeof(s_prog);
    zn_wp_program_t stored;
    esp_err_t err = nvs_open(WP_NVS_NS, NVS_READONLY, &h);
    bool loaded = false;

    if (err == ESP_OK) {
        len = sizeof(stored);
        err = nvs_get_blob(h, WP_NVS_KEY, &stored, &len);
        nvs_close(h);
        if (err == ESP_OK && len == sizeof(stored)) {
            if (stored.magic != ZN_WP_MAGIC) {
                ESP_LOGE(TAG, "stored program has a bad magic -> ALL-OFF defaults");
            } else if (stored.size != sizeof(stored)) {
                ESP_LOGE(TAG, "stored program size %u != %u -> ALL-OFF defaults",
                         (unsigned)stored.size, (unsigned)sizeof(stored));
            } else if (stored.crc32 != wp_crc(&stored)) {
                ESP_LOGE(TAG, "stored program CRC mismatch -> ALL-OFF defaults");
            } else if (stored.version > ZN_WP_VERSION) {
                ESP_LOGE(TAG, "stored program is v%u, we speak v%u -> ALL-OFF defaults",
                         (unsigned)stored.version, ZN_WP_VERSION);
            } else {
                s_prog = stored;          /* future: field-wise upgrade if version < ours */
                loaded = true;
            }
        }
    }

    if (loaded) {
        uint8_t bad = 0xFF;
        zn_wp_err_t v = zn_wp_validate(&s_prog, &bad);
        if (v != ZN_WP_OK) {
            /* Refuse to run a program we cannot vouch for. */
            ESP_LOGE(TAG, "stored program invalid (rule %u: %s) -> ALL-OFF defaults",
                     (unsigned)bad, zn_wp_err_str(v));
            zn_wp_defaults(&s_prog);
            loaded = false;
        }
    }

    if (!loaded) {
        if (legacy) wp_migrate_from_settings(legacy);
        s_dirty = true;
        (void)wp_persist_locked();
        s_dirty = false;
    }

    if (s_prog.flags & ZN_WP_PF_ALLOW_NO_MOISTURE) {
        ESP_LOGW(TAG, "ALLOW_NO_MOISTURE is SET — moisture conditions will pass WITHOUT a "
                      "reading. This is the old fail-open behaviour; clear it unless you "
                      "really mean it.");
    }

    s_inited = true;
    int enabled = 0;
    for (int i = 0; i < ZN_WP_MAX_RULES; i++) if (s_prog.rule[i].enabled) enabled++;
    ESP_LOGI(TAG, "ready: automation=%s, %d/%d rules enabled, profile %u, "
                  "budget %us/day, max %u runs/day",
             s_prog.automation_enabled ? "ON" : "off", enabled, ZN_WP_MAX_RULES,
             (unsigned)s_prog.active_profile, (unsigned)s_prog.daily_budget_s,
             (unsigned)s_prog.daily_max_runs);
    return ESP_OK;
}

/* ---- access ----------------------------------------------------------------------- */

void zn_wp_get(zn_wp_program_t *out)
{
    LOCK();
    *out = s_prog;
    UNLOCK();
}

esp_err_t zn_wp_put(const zn_wp_program_t *in, uint8_t *bad_rule)
{
    zn_wp_err_t v = zn_wp_validate(in, bad_rule);
    if (v != ZN_WP_OK) {
        ESP_LOGW(TAG, "rejected program: %s", zn_wp_err_str(v));
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t serial;
    LOCK();
    zn_wp_program_t next = *in;
    next.magic   = ZN_WP_MAGIC;          /* never trust the caller with the header */
    next.version = ZN_WP_VERSION;
    next.size    = (uint16_t)sizeof(next);
    s_prog = next;
    wp_mark_dirty_locked();
    serial = s_serial;
    UNLOCK();

    if (s_change_cb) s_change_cb(serial);
    return ESP_OK;
}

esp_err_t zn_wp_rule_get(uint8_t idx, zn_wp_rule_t *out)
{
    if (idx >= ZN_WP_MAX_RULES) return ESP_ERR_INVALID_ARG;
    LOCK();
    *out = s_prog.rule[idx];
    UNLOCK();
    return ESP_OK;
}

esp_err_t zn_wp_rule_put(uint8_t idx, const zn_wp_rule_t *r)
{
    if (idx >= ZN_WP_MAX_RULES) return ESP_ERR_INVALID_ARG;
    zn_wp_err_t v = zn_wp_validate_rule(r);
    if (v != ZN_WP_OK) {
        ESP_LOGW(TAG, "rejected rule %u: %s", (unsigned)idx, zn_wp_err_str(v));
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t serial;
    LOCK();
    s_prog.rule[idx] = *r;
    uint8_t n = 0;
    for (int i = 0; i < ZN_WP_MAX_RULES; i++) {
        if (s_prog.rule[i].trigger != ZN_WP_TRIG_DISABLED ||
            s_prog.rule[i].action  != ZN_WP_ACT_NONE) n = (uint8_t)(i + 1);
    }
    s_prog.rule_count = n;
    wp_mark_dirty_locked();
    serial = s_serial;
    UNLOCK();

    ESP_LOGI(TAG, "rule %u updated: %s, trigger %u, action %u, pulse %us",
             (unsigned)idx, r->enabled ? "ENABLED" : "disabled",
             (unsigned)r->trigger, (unsigned)r->action, (unsigned)r->pulse_s);
    if (s_change_cb) s_change_cb(serial);
    return ESP_OK;
}

uint32_t zn_wp_serial(void) { return s_serial; }

void zn_wp_register_change_cb(zn_wp_change_cb_t cb) { s_change_cb = cb; }

bool zn_wp_automation_enabled(void)
{
    LOCK();
    bool en = s_prog.automation_enabled != 0;
    UNLOCK();
    return en;
}

esp_err_t zn_wp_set_automation_enabled(bool en)
{
    uint32_t serial;
    LOCK();
    if ((s_prog.automation_enabled != 0) == en) { UNLOCK(); return ESP_OK; }
    s_prog.automation_enabled = en ? 1 : 0;
    wp_mark_dirty_locked();
    serial = s_serial;
    UNLOCK();

    ESP_LOGI(TAG, "automation %s", en ? "ENABLED" : "disabled");
    if (s_change_cb) s_change_cb(serial);
    return ESP_OK;
}
