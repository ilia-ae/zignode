/*
 * watering_engine.c — the watering decision engine.
 *
 * One task, one tick, one decision. See watering_engine.h for the hard rules.
 *
 * Concurrency: the tick task is the only writer of the runtime state below. Config comes
 * from watering_program.c as an atomic snapshot. No lock is ever held across a zn_pump_*
 * call, because the pump fires its state callback outside its own lock but the Zigbee lock
 * may be held on that path — the same lock-ordering contract the old scheduler documented.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "sdkconfig.h"
#include "zn_internal.h"
#include "watering_engine.h"
#include "watering_program.h"
#include "pump_control.h"
#include "moisture.h"
#include "event_log.h"
#include "time_source.h"
#include "zn_notify.h"
#include "zigbee_device.h"
#include "app_config.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "water";

#define WE_TICK_MS        5000
#define WE_STATS_NS       "plantpump"
#define WE_STATS_KEY      "wstats"
#define WE_STATS_MAGIC    0x57535431u    /* 'WST1' */
#define WE_WINDOW_S       86400u         /* rolling day when there is no wall clock */
#define WE_COOLDOWN_TRIES 3

/* ---- persisted accounting -----------------------------------------------------------
 * The daily budget MUST survive a reboot: otherwise power-cycling (or a reboot loop)
 * hands out a fresh allowance every time, which is exactly the failure the budget exists
 * to prevent. Kept small and written debounced. */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint32_t window_start_s;                  /* monotonic-ish anchor of the current day */
    uint16_t day_run_s;                       /* pump-seconds used by automation today   */
    uint16_t day_runs;                        /* automation cycles started today         */
    uint16_t rule_day_s[ZN_WP_MAX_RULES];
    uint32_t rule_last_fire_s[ZN_WP_MAX_RULES];
    uint32_t rule_last_eval_s[ZN_WP_MAX_RULES];
    uint32_t last_fire_s;                     /* any automation cycle                    */
    uint32_t boot_count;
    uint32_t crc32;
} we_stats_t;

static we_stats_t s_st;
static bool       s_st_dirty;
static int64_t    s_boot_epoch_s;   /* uptime offset so persisted seconds stay comparable */

/* ---- runtime ---- */
static zn_wp_program_t  s_prog;             /* snapshot, refreshed on change            */
static volatile bool    s_prog_stale = true;
static zn_we_state_t    s_state = ZN_WE_IDLE;
static zn_we_veto_t     s_veto  = ZN_WE_VETO_NONE;
static uint8_t          s_rule_idx = 0xFF;
static uint8_t          s_pulses_done;
static uint32_t         s_my_run_seq;
static uint32_t         s_phase_since_s;
static uint32_t         s_cycle_start_s;
static uint16_t         s_cycle_run_s;
static uint8_t          s_cooldown_tries;
static bool             s_moist_latch[ZN_WP_MAX_RULES];
static uint8_t          s_pending_rule = 0xFF;   /* "run this now" request              */
static zn_we_state_cb_t s_cb;

/* ---- moisture bus ---- */
typedef struct { bool valid; uint8_t pct; uint32_t at_s; } m_slot_t;
static m_slot_t s_m[ZN_MSRC__COUNT];

/* seconds since boot; the engine's only clock until Stage C adds a wall clock */
static inline uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

/* ================================ stats ==================================== */

static uint32_t st_crc(const we_stats_t *s)
{
    return esp_rom_crc32_le(0, (const uint8_t *)s, sizeof(*s) - sizeof(s->crc32));
}

static void st_defaults(void)
{
    memset(&s_st, 0, sizeof(s_st));
    s_st.magic = WE_STATS_MAGIC;
    s_st.version = 1;
    s_st.size = (uint16_t)sizeof(s_st);
    s_st.window_start_s = now_s();
}

static void st_save(void)
{
    nvs_handle_t h;
    if (nvs_open(WE_STATS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    s_st.crc32 = st_crc(&s_st);
    if (nvs_set_blob(h, WE_STATS_KEY, &s_st, sizeof(s_st)) == ESP_OK) nvs_commit(h);
    nvs_close(h);
    s_st_dirty = false;
}

static void st_load(void)
{
    nvs_handle_t h;
    we_stats_t in;
    size_t len = sizeof(in);
    st_defaults();
    if (nvs_open(WE_STATS_NS, NVS_READONLY, &h) != ESP_OK) return;
    esp_err_t err = nvs_get_blob(h, WE_STATS_KEY, &in, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(in) || in.magic != WE_STATS_MAGIC ||
        in.size != sizeof(in) || in.crc32 != st_crc(&in)) {
        return;                     /* fresh counters: strictly the safer direction */
    }
    /* KEEP the counters across the reboot — a reboot must never grant budget. The
     * rolling window restarts now, which can only make the budget stricter. */
    s_st = in;
    s_st.window_start_s = now_s();
    s_st.boot_count++;
    /* Persisted timestamps came from a previous uptime epoch and are not comparable to
     * our now_s(). Treat "last fired" as NOW (conservative: gaps must elapse again). */
    uint32_t n = now_s();
    s_st.last_fire_s = s_st.last_fire_s ? n : 0;
    for (int i = 0; i < ZN_WP_MAX_RULES; i++) {
        if (s_st.rule_last_fire_s[i]) s_st.rule_last_fire_s[i] = n;
        s_st.rule_last_eval_s[i] = n;      /* wait a full period after a boot */
    }
    s_st_dirty = true;
}

static void st_roll_day_if_due(void)
{
    uint32_t n = now_s();
    if ((uint32_t)(n - s_st.window_start_s) < WE_WINDOW_S) return;
    ESP_LOGI(TAG, "daily budget window rolled (used %us / %u runs)",
             (unsigned)s_st.day_run_s, (unsigned)s_st.day_runs);
    s_st.window_start_s = n;
    s_st.day_run_s = 0;
    s_st.day_runs  = 0;
    zn_pump_reset_day_total();       /* keep the display's "today" on the same window as the budget */
    memset(s_st.rule_day_s, 0, sizeof(s_st.rule_day_s));
    s_st_dirty = true;
}

/* ================================ moisture ================================== */

void zn_we_publish_moisture(zn_msrc_t src, int percent)
{
    if (src >= ZN_MSRC__COUNT) return;
    if (percent < 0 || percent > 100) { s_m[src].valid = false; return; }
    s_m[src].valid = true;
    s_m[src].pct   = (uint8_t)percent;
    s_m[src].at_s  = now_s();
}

/* Freshest valid sample within max_age_s; ties prefer the lower enum (local probe). */
static bool m_best(uint32_t max_age_s, uint8_t *pct, uint32_t *age_s, zn_msrc_t *src)
{
    bool found = false;
    uint32_t best_age = UINT32_MAX;
    uint32_t n = now_s();
    for (int i = 0; i < ZN_MSRC__COUNT; i++) {
        if (!s_m[i].valid) continue;
        uint32_t age = n - s_m[i].at_s;
        if (age > max_age_s) continue;
        if (!found || age < best_age) {
            found = true; best_age = age;
            if (pct) *pct = s_m[i].pct;
            if (src) *src = (zn_msrc_t)i;
        }
    }
    if (found && age_s) *age_s = best_age;
    return found;
}

int zn_we_effective_moisture(uint8_t *age_min, zn_msrc_t *src)
{
    uint8_t pct; uint32_t age;
    uint32_t max_age = (uint32_t)s_prog.moist_max_age_min * 60u;
    if (max_age == 0) max_age = 180u * 60u;
    if (!m_best(max_age, &pct, &age, src)) {
        if (age_min) *age_min = 0xFF;
        return -1;
    }
    if (age_min) *age_min = (uint8_t)((age / 60u) > 254 ? 254 : (age / 60u));
    return pct;
}

/* ================================ helpers =================================== */

static inline uint16_t scaled(uint16_t v)
{
    uint8_t s = s_prog.profile[s_prog.active_profile].scale_pct;
    if (s == 0 || s == 100) return v;
    uint32_t r = ((uint32_t)v * s) / 100u;
    return (uint16_t)(r > 0xFFFF ? 0xFFFF : r);
}

static uint16_t eff_daily_budget(void)
{
    uint16_t b = s_prog.profile[s_prog.active_profile].daily_budget_s;
    if (b == 0) b = s_prog.daily_budget_s;
    return scaled(b);
}

static uint32_t eff_max_age_s(const zn_wp_rule_t *r)
{
    uint16_t m = r->moist_max_age_min ? r->moist_max_age_min : s_prog.moist_max_age_min;
    if (m == 0) m = 180;
    return (uint32_t)m * 60u;
}

static void set_veto(zn_we_veto_t v, uint8_t rule)
{
    if (s_veto == v) return;              /* only log transitions, never spam the ring */
    s_veto = v;
    if (v != ZN_WE_VETO_NONE) {
        ESP_LOGI(TAG, "no watering: veto=%d rule=%u", (int)v, (unsigned)rule);
        zn_event_log_add(EVT_AUTO_STOP, (uint16_t)((rule << 8) | (uint8_t)v));
    }
}

static void fire_state_cb(bool watering)
{
    if (s_cb) s_cb(watering);
}

/* ================================ cycle ===================================== */

static void end_cycle(const char *why)
{
    bool was = (s_state == ZN_WE_PULSING || s_state == ZN_WE_SOAKING);
    uint8_t idx = s_rule_idx;
    ESP_LOGI(TAG, "cycle end (rule %u, %u pulses, %us): %s",
             (unsigned)idx, (unsigned)s_pulses_done, (unsigned)s_cycle_run_s, why);
    s_state = ZN_WE_IDLE;
    s_rule_idx = 0xFF;
    s_pulses_done = 0;
    s_cycle_run_s = 0;
    s_cooldown_tries = 0;
    s_st_dirty = true;
    st_save();                            /* cycle boundaries persist immediately */
    if (was) fire_state_cb(false);
}

/* Ask the pump for one pulse, respecting every budget. Returns true if it started. */
static bool start_pulse(const zn_wp_rule_t *r, uint8_t idx)
{
    uint16_t budget_left = 0xFFFF;
    uint16_t day_budget = eff_daily_budget();
    if (day_budget > s_st.day_run_s) budget_left = (uint16_t)(day_budget - s_st.day_run_s);
    else                             budget_left = 0;

    if ((r->cond_flags & ZN_WP_COND_RULE_BUDGET) && r->budget_s) {
        uint16_t rb = scaled(r->budget_s);
        uint16_t left = (rb > s_st.rule_day_s[idx]) ? (uint16_t)(rb - s_st.rule_day_s[idx]) : 0;
        if (left < budget_left) budget_left = left;
    }
    if (budget_left == 0) { set_veto(ZN_WE_VETO_BUDGET_DAY, idx); return false; }

    uint16_t pulse = scaled(r->pulse_s);
    if (pulse > budget_left) pulse = budget_left;   /* never exceed the daily allowance */
    if (pulse == 0) return false;

    esp_err_t rc = zn_pump_run_for(pulse, false);   /* automatic: max-runtime + min-off + dry-run */
    if (rc != ESP_OK) {
        uint8_t fl = zn_pump_status_flags();
        if ((fl & PUMP_FLAG_COOLDOWN) && s_cooldown_tries < WE_COOLDOWN_TRIES) {
            s_cooldown_tries++;
            ESP_LOGI(TAG, "pulse deferred: min-off cooldown (try %u)",
                     (unsigned)s_cooldown_tries);
            return false;                            /* retried on a later tick */
        }
        ESP_LOGW(TAG, "pulse refused (%s, flags 0x%02x)", esp_err_to_name(rc), fl);
        set_veto(ZN_WE_VETO_BLOCKED, idx);
        return false;
    }

    s_my_run_seq = zn_pump_run_seq();
    s_pulses_done++;
    s_phase_since_s = now_s();
    s_cooldown_tries = 0;
    if (s_pulses_done == 1) {
        s_cycle_start_s = now_s();
        s_st.day_runs++;
        s_st.last_fire_s = now_s();
        s_st.rule_last_fire_s[idx] = now_s();
        s_st_dirty = true;
        zn_event_log_add(EVT_AUTO_START, (uint16_t)((idx << 8) | r->trigger));
    }
    ESP_LOGI(TAG, "rule %u: pulse %u for %us (day %us/%us, runs %u/%u)",
             (unsigned)idx, (unsigned)s_pulses_done, (unsigned)pulse,
             (unsigned)s_st.day_run_s, (unsigned)day_budget,
             (unsigned)s_st.day_runs, (unsigned)s_prog.daily_max_runs);
    s_state = ZN_WE_PULSING;
    set_veto(ZN_WE_VETO_NONE, idx);
    return true;
}

/* ================================ evaluation ================================ */

static bool rule_due(const zn_wp_rule_t *r, uint8_t idx, bool forced)
{
    if (forced) return true;
    uint32_t n = now_s();

    switch (r->trigger) {
    case ZN_WP_TRIG_DISABLED:
        return false;

    case ZN_WP_TRIG_ON_DEMAND:
        return false;                        /* only via zn_we_run_rule_now() */

    case ZN_WP_TRIG_TIME_OF_DAY: {
        uint16_t nowm; uint8_t today;
        if (!zn_time_of_day(&nowm, &today)) {
            /* Still refuse rather than approximate a time of day from uptime: watering at
             * roughly the right hour is worse than not watering. */
            set_veto(ZN_WE_VETO_NO_CLOCK, idx);
            return false;
        }
        if (r->dow_mask && !(r->dow_mask & today)) return false;      /* not one of its days */

        /* Catch-up window: a device that was rebooting or off the network at 06:00 should
         * still water at 06:12, but not at 18:00. */
        const uint16_t catchup = r->tod_catchup_min ? r->tod_catchup_min : 30;
        if (nowm < r->tod_min || nowm > (uint16_t)(r->tod_min + catchup)) return false;

        /* At most once per 23 h, so a rule cannot fire repeatedly across its whole window.
         * Persisted, so it survives a reboot inside the window. */
        if (s_st.rule_last_eval_s[idx] &&
            (uint32_t)(n - s_st.rule_last_eval_s[idx]) < 23u * 3600u) return false;
        s_st.rule_last_eval_s[idx] = n;
        s_st_dirty = true;
        return true;
    }

    case ZN_WP_TRIG_EVERY_N_MIN: {
        if (r->every_min == 0) return false;
        uint32_t period = (uint32_t)r->every_min * 60u;
        if ((uint32_t)(n - s_st.rule_last_eval_s[idx]) < period) return false;
        /* Re-arm on every due evaluation, watered or not: every_min is an honest rate
         * limiter ("look at most this often"). The reactive path is a MOISTURE_LOW rule. */
        s_st.rule_last_eval_s[idx] = n;
        s_st_dirty = true;
        return true;
    }

    case ZN_WP_TRIG_MOISTURE_LOW: {
        uint8_t pct; uint32_t age;
        if (!m_best(eff_max_age_s(r), &pct, &age, NULL)) {
            set_veto(ZN_WE_VETO_MOIST_STALE, idx);   /* fail closed */
            return false;
        }
        bool below = pct < r->moist_below_pct;
        bool edge  = below && !s_moist_latch[idx];
        s_moist_latch[idx] = below;                  /* edge, not level */
        return edge;
    }
    default:
        return false;
    }
}

static bool rule_conditions_ok(const zn_wp_rule_t *r, uint8_t idx)
{
    uint32_t n = now_s();

    if (r->cond_flags & (ZN_WP_COND_REQUIRE_CLOCK | ZN_WP_COND_TIME_WINDOW)) {
        uint16_t nowm;
        if (!zn_time_of_day(&nowm, NULL)) {
            set_veto(ZN_WE_VETO_NO_CLOCK, idx);
            return false;
        }
        if (r->cond_flags & ZN_WP_COND_TIME_WINDOW) {
            const uint16_t a = r->win_start_min, b = r->win_end_min;
            /* a == b means "window unused". A window that wraps midnight (22:00-06:00) is
             * the normal case for watering, so it has to be handled, not rejected. */
            const bool inside = (a == b) ? true
                              : (a < b)  ? (nowm >= a && nowm < b)
                                         : (nowm >= a || nowm < b);
            if (!inside) {
                set_veto(ZN_WE_VETO_NOT_DUE, idx);
                return false;
            }
        }
    }
    if (r->cond_flags & (ZN_WP_COND_MOIST_BELOW | ZN_WP_COND_REQUIRE_FRESH)) {
        uint8_t pct; uint32_t age;
        if (!m_best(eff_max_age_s(r), &pct, &age, NULL)) {
            /* THE fail-closed rule. The old scheduler treated this as "dry". */
            if (!(s_prog.flags & ZN_WP_PF_ALLOW_NO_MOISTURE)) {
                set_veto(ZN_WE_VETO_MOIST_STALE, idx);
                return false;
            }
        } else if ((r->cond_flags & ZN_WP_COND_MOIST_BELOW) && pct >= r->moist_below_pct) {
            set_veto(ZN_WE_VETO_MOIST_NOT_DRY, idx);
            return false;
        }
    }
    if ((r->cond_flags & ZN_WP_COND_MIN_GAP) && r->min_gap_min &&
        s_st.rule_last_fire_s[idx] &&
        (uint32_t)(n - s_st.rule_last_fire_s[idx]) < (uint32_t)r->min_gap_min * 60u) {
        set_veto(ZN_WE_VETO_MIN_GAP, idx);
        return false;
    }
    if ((r->cond_flags & ZN_WP_COND_RULE_BUDGET) && r->budget_s &&
        s_st.rule_day_s[idx] >= scaled(r->budget_s)) {
        set_veto(ZN_WE_VETO_BUDGET_RULE, idx);
        return false;
    }
    return true;
}

static void evaluate(void)
{
    uint32_t n = now_s();

    /* device-wide gates first — they veto every rule */
    if (s_prog.daily_max_runs && s_st.day_runs >= s_prog.daily_max_runs) {
        set_veto(ZN_WE_VETO_MAX_RUNS, 0xFF); return;
    }
    if (s_st.day_run_s >= eff_daily_budget()) {
        set_veto(ZN_WE_VETO_BUDGET_DAY, 0xFF); return;
    }
    if (s_st.last_fire_s && s_prog.global_min_gap_min &&
        (uint32_t)(n - s_st.last_fire_s) < (uint32_t)s_prog.global_min_gap_min * 60u) {
        set_veto(ZN_WE_VETO_MIN_GAP, 0xFF); return;
    }

    uint8_t forced = s_pending_rule;
    s_pending_rule = 0xFF;

    bool any_candidate = false;
    for (uint8_t i = 0; i < ZN_WP_MAX_RULES; i++) {
        const zn_wp_rule_t *r = &s_prog.rule[i];
        bool forced_this = (forced == i);

        if (!r->enabled && !forced_this) continue;
        if (!(r->profile_mask & (1u << s_prog.active_profile)) && !forced_this) continue;
        if (r->action == ZN_WP_ACT_NONE || r->pulse_s == 0) continue;
        any_candidate = true;

        if (!rule_due(r, i, forced_this)) continue;
        if (!rule_conditions_ok(r, i))    continue;

        if (start_pulse(r, i)) {
            s_rule_idx = i;
            fire_state_cb(true);
            return;                        /* first match wins; one cycle at a time */
        }
        return;                            /* refused (cooldown/budget) — retry later */
    }
    if (!any_candidate) set_veto(ZN_WE_VETO_NO_RULE, 0xFF);
    else if (s_veto == ZN_WE_VETO_NONE) set_veto(ZN_WE_VETO_NOT_DUE, 0xFF);
}

/* ================================ tick ====================================== */

static void tick(void)
{
    if (s_prog_stale) { zn_wp_get(&s_prog); s_prog_stale = false; }

    /* 1. local sensor -> bus + report out (unchanged outward behaviour) */
#if CONFIG_ZIGNODE_ENABLE_MOISTURE
    bool m_en = zn_moisture_is_enabled();
    bool m_ok = zn_moisture_ok();
    int  pct  = (m_en && m_ok) ? zn_moisture_read_percent() : -1;
    zn_we_publish_moisture(ZN_MSRC_LOCAL_ADC, pct);
    zn_notify_moisture(pct);

    /* 2. dry-run gate — a FAULTED LOCAL SENSOR still blocks starts and forces OFF.
     *    Staleness of an external value deliberately does NOT touch this gate: it also
     *    blocks manual runs, and the user must always be able to water by hand. */
    if (m_en && !m_ok) zn_pump_set_run_permitted(false, true);
    else               zn_pump_set_run_permitted(true, false);
#else
    zn_pump_set_run_permitted(true, false);
#endif

    st_roll_day_if_due();

    /* keep HA's diagnostics live: effective moisture + age + source, engine state,
     * last veto, today's usage, program serial */
    zn_zigbee_report_engine();

    /* 3. ownership: never fight a run we do not own */
    bool on = zn_pump_is_on();
    if (on && (zn_pump_run_source() != PUMP_SRC_AUTO || zn_pump_run_seq() != s_my_run_seq)) {
        if (s_state == ZN_WE_PULSING || s_state == ZN_WE_SOAKING) end_cycle("manual took over");
        s_state = ZN_WE_MANUAL_YIELD;
        return;
    }
    if (!on && s_state == ZN_WE_MANUAL_YIELD) s_state = ZN_WE_IDLE;

    /* 4. advance our own cycle */
    if (s_state == ZN_WE_PULSING) {
        s_cycle_run_s = (uint16_t)(s_cycle_run_s + WE_TICK_MS / 1000);
        s_st.day_run_s = (uint16_t)(s_st.day_run_s + WE_TICK_MS / 1000);
        if (s_rule_idx < ZN_WP_MAX_RULES) {
            s_st.rule_day_s[s_rule_idx] =
                (uint16_t)(s_st.rule_day_s[s_rule_idx] + WE_TICK_MS / 1000);
        }
        s_st_dirty = true;

        const zn_wp_rule_t *r = &s_prog.rule[s_rule_idx < ZN_WP_MAX_RULES ? s_rule_idx : 0];

        if (!zn_we_is_enabled())                       { zn_pump_set(false); end_cycle("automation turned off"); return; }
        if (s_st.day_run_s >= eff_daily_budget())       { zn_pump_set(false); end_cycle("daily budget reached"); return; }

        if (r->action == ZN_WP_ACT_SOAK && r->moist_stop_pct != 100) {
            uint8_t pct; uint32_t age;
            if (m_best(eff_max_age_s(r), &pct, &age, NULL) && pct > r->moist_stop_pct) {
                zn_pump_set(false); end_cycle("target moisture reached"); return;
            }
        }
        if (!zn_pump_is_on()) {                         /* pulse finished on its own */
            if (zn_pump_status_flags() & PUMP_FLAG_MAXRUN_TRIPPED) {
                zn_event_log_add(EVT_FAULT, zn_pump_status_flags());
                end_cycle("max-runtime cutoff"); return;
            }
            if (r->action == ZN_WP_ACT_PULSE) { end_cycle("pulse done"); return; }
            s_phase_since_s = now_s();
            s_state = ZN_WE_SOAKING;
        }
        return;
    }

    if (s_state == ZN_WE_SOAKING) {
        const zn_wp_rule_t *r = &s_prog.rule[s_rule_idx < ZN_WP_MAX_RULES ? s_rule_idx : 0];
        if (!zn_we_is_enabled()) { end_cycle("automation turned off"); return; }
        if ((uint32_t)(now_s() - s_cycle_start_s) >= ZN_WP_CYCLE_HARD_MAX_S) {
            end_cycle("cycle hard cap"); return;
        }
        if ((uint32_t)(now_s() - s_phase_since_s) < scaled(r->soak_s)) return;

        if (s_pulses_done >= (r->max_pulses ? r->max_pulses : 1)) { end_cycle("max pulses"); return; }

        if (r->moist_stop_pct != 100) {
            uint8_t pct; uint32_t age;
            if (!m_best(eff_max_age_s(r), &pct, &age, NULL)) {
                if (!(s_prog.flags & ZN_WP_PF_ALLOW_NO_MOISTURE)) {
                    end_cycle("no fresh moisture — refusing to soak blind"); return;
                }
            } else if (pct > r->moist_stop_pct) {
                end_cycle("target moisture reached"); return;
            }
        }
        if (!start_pulse(r, s_rule_idx)) {
            /* budget/cooldown refused the next pulse; keep waiting or give up */
            if (s_cooldown_tries == 0) end_cycle("next pulse refused");
        }
        return;
    }

    /* 5. idle: consider starting */
    if (!zn_we_is_enabled())                       { set_veto(ZN_WE_VETO_AUTOMATION_OFF, 0xFF); return; }
    if (now_s() < s_prog.boot_grace_s)             { set_veto(ZN_WE_VETO_BOOT_GRACE, 0xFF); return; }
    if (zn_pump_is_on())                           { set_veto(ZN_WE_VETO_PUMP_BUSY, 0xFF); return; }
    evaluate();
}

static void we_task(void *arg)
{
    (void)arg;
    TickType_t last = xTaskGetTickCount();
    uint32_t save_countdown = 12;                   /* ~60 s debounce for stats */
    for (;;) {
        tick();
        if (s_st_dirty && --save_countdown == 0) { st_save(); save_countdown = 12; }
        else if (!s_st_dirty)                    { save_countdown = 12; }
        vTaskDelayUntil(&last, pdMS_TO_TICKS(WE_TICK_MS));
    }
}

/* ================================ public =================================== */

static void on_program_changed(uint32_t serial)
{
    (void)serial;
    s_prog_stale = true;      /* the tick task re-snapshots; never edit s_prog here */
}

esp_err_t zn_we_init(void)
{
    s_boot_epoch_s = 0;
    st_load();
    zn_wp_get(&s_prog);
    s_prog_stale = false;
    zn_wp_register_change_cb(on_program_changed);

    for (int i = 0; i < ZN_MSRC__COUNT; i++) s_m[i].valid = false;

    if (xTaskCreate(we_task, "water", 4096, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "engine up: tick=%dms, boot grace %us, budget %us/day, max %u runs/day, "
                  "fail-closed moisture=%s",
             WE_TICK_MS, (unsigned)s_prog.boot_grace_s, (unsigned)eff_daily_budget(),
             (unsigned)s_prog.daily_max_runs,
             (s_prog.flags & ZN_WP_PF_ALLOW_NO_MOISTURE) ? "NO (opt-out set!)" : "yes");
    return ESP_OK;
}

void zn_we_set_enabled(bool en) { zn_wp_set_automation_enabled(en); s_prog_stale = true; }
bool zn_we_is_enabled(void)     { return zn_wp_automation_enabled(); }

esp_err_t zn_we_run_rule_now(uint8_t rule_idx)
{
    if (rule_idx == 0xFF) {                       /* abort the current cycle */
        if (s_state == ZN_WE_PULSING) zn_pump_set(false);
        if (s_state == ZN_WE_PULSING || s_state == ZN_WE_SOAKING) end_cycle("aborted on request");
        return ESP_OK;
    }
    if (rule_idx >= ZN_WP_MAX_RULES) return ESP_ERR_INVALID_ARG;
    s_pending_rule = rule_idx;                    /* honoured on the next tick */
    return ESP_OK;
}

zn_we_state_t zn_we_state(void)      { return s_state; }
zn_we_veto_t  zn_we_last_veto(void)  { return s_veto; }
uint16_t      zn_we_today_run_s(void){ return s_st.day_run_s; }
uint8_t       zn_we_today_runs(void) { return (uint8_t)s_st.day_runs; }
void zn_we_register_state_cb(zn_we_state_cb_t cb) { s_cb = cb; }

/* ---- module descriptor (v2 registry). The state cb is armed by zignode.c AFTER the whole
 *      registry has initialised (zn_we_set_enabled does not fire it synchronously). ---- */
#if CONFIG_ZIGNODE_ENABLE_SCHEDULER
#include "zn_module.h"
#include "nvs_store.h"
#include "watering_program.h"
static esp_err_t we_mod_init(void)
{
    esp_err_t e = zn_we_init();
    zn_we_set_enabled(zn_settings()->auto_enabled && zn_wp_automation_enabled());
    return e;
}
const zn_module_t zn_mod_watering_engine = { .name = "watering_engine", .init = we_mod_init };
#endif
