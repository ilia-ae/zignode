/*
 * watering_program.h — the programmable watering model ("automation constructor").
 *
 * Pure data + persistence + validation. No threads, no GPIO, no radio: the engine
 * (watering_engine.c) and the transports (Zigbee cursor, future web UI) are both just
 * clients of this module, so they can never disagree about what the program says.
 *
 * DESIGN RULES THAT MATTER
 *
 *  1. Everything is OFF by default. A factory-fresh device waters NOTHING until the user
 *     deliberately enables automation, enables a rule, puts that rule in the active
 *     profile, and gives it a non-zero action. Four independent switches.
 *
 *  2. Fail CLOSED on moisture. A rule that *references* soil moisture and has no fresh
 *     reading is SKIPPED — never treated as "dry". The old scheduler did the opposite
 *     (`dry = !moisture_enabled || ...`), so with the sensor absent or disabled — which is
 *     the default on both boards, since PUMP_MODE_BOTH consumes both Grove pins — it
 *     watered on a blind timer while Home Assistant displayed a threshold that did nothing.
 *
 *  3. Budgets are the backstop. Per-day seconds and per-day run count bound every other
 *     bug in the engine, and they are persisted so a reboot cannot reset them.
 *
 *  4. One writer, versioned blob, CRC. The program is a single fixed-size NVS blob with a
 *     magic, a version and a CRC32; anything unexpected falls back to the all-off defaults
 *     rather than to a half-parsed program.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "nvs_store.h"   /* pump_settings_t, for the one-time migration */

/* ---- capacities -------------------------------------------------------------------
 * 8 rules is not a guess: the Zigbee surface uses a cursor, so the attribute count is
 * independent of this number, and a rule is 32 B — 8 rules = 256 B, the whole program
 * 352 B, one atomic nvs_set_blob, ~1.5 % of the 24 KB nvs partition. Eight covers a
 * morning slot + an evening slot + a moisture emergency + a fallback + spares. */
#define PP_WP_MAX_RULES     8
#define PP_WP_MAX_PROFILES  4

#define PP_WP_MAGIC         0x57503031u   /* 'WP01' */
#define PP_WP_VERSION       1

/* Hard ceilings the engine enforces regardless of what a rule asks for. */
#define PP_WP_MAX_PULSES_CEIL   20
#define PP_WP_CYCLE_HARD_MAX_S  (4 * 3600)

/* ---- triggers: what makes a rule *consider* running ---- */
typedef enum {
    PP_WP_TRIG_DISABLED     = 0,  /* DEFAULT — inert; the rule never fires by itself   */
    PP_WP_TRIG_TIME_OF_DAY  = 1,  /* tod_min on the days in dow_mask; needs a clock    */
    PP_WP_TRIG_EVERY_N_MIN  = 2,  /* relative: re-evaluate every every_min minutes     */
    PP_WP_TRIG_MOISTURE_LOW = 3,  /* edge: a FRESH reading crossed below moist_below   */
    PP_WP_TRIG_ON_DEMAND    = 4,  /* only via an explicit "run this rule now"          */
} pp_wp_trigger_t;

/* ---- actions: what running actually does ---- */
typedef enum {
    PP_WP_ACT_NONE  = 0,   /* DEFAULT — does nothing even when triggered              */
    PP_WP_ACT_PULSE = 1,   /* a single pulse of pulse_s                                */
    PP_WP_ACT_SOAK  = 2,   /* pulse -> wait soak_s -> re-check; until wet or capped    */
} pp_wp_action_t;

/* ---- conditions (rule.cond_flags): extra gates checked after the trigger ---- */
#define PP_WP_COND_MOIST_BELOW    (1u << 0)  /* need a FRESH reading < moist_below_pct */
#define PP_WP_COND_TIME_WINDOW    (1u << 1)  /* need local time in [win_start,win_end) */
#define PP_WP_COND_MIN_GAP        (1u << 2)  /* need min_gap_min since THIS rule fired */
#define PP_WP_COND_RULE_BUDGET    (1u << 3)  /* need this rule's daily budget_s left   */
#define PP_WP_COND_REQUIRE_CLOCK  (1u << 4)  /* refuse without a valid wall clock      */
#define PP_WP_COND_REQUIRE_FRESH  (1u << 5)  /* refuse without a fresh reading         */

/* ---- rule.flags ---- */
#define PP_WP_RF_LEGACY           (1u << 0)  /* seeded by the one-time migration       */

/* ---- program.flags ---- */
/* DEFAULT 0. When set, a stale/absent moisture reading SATISFIES moisture conditions —
 * i.e. exactly the old fail-open behaviour. Opt-in only, and logged loudly every boot. */
#define PP_WP_PF_ALLOW_NO_MOISTURE (1u << 0)
/* DEFAULT 0 = a soak cycle interrupted by a reboot is abandoned, not resumed. */
#define PP_WP_PF_RESUME_CYCLE      (1u << 1)

/* ---- one rule: exactly 32 bytes ---- */
typedef struct __attribute__((packed)) {
    uint8_t  enabled;            /* 0 = inert                              DEFAULT 0   */
    uint8_t  trigger;            /* pp_wp_trigger_t                        DEFAULT 0   */
    uint8_t  action;             /* pp_wp_action_t                         DEFAULT 0   */
    uint8_t  profile_mask;       /* bit i = eligible while profile i active DEFAULT 0  */

    uint16_t tod_min;            /* local minutes past midnight, 0..1439    DEFAULT 0  */
    uint8_t  dow_mask;           /* bit0=Mon .. bit6=Sun; 0 = no day        DEFAULT 0  */
    uint8_t  tod_catchup_min;    /* still fire if we booted late            DEFAULT 30 */

    uint16_t every_min;          /* EVERY_N_MIN period                      DEFAULT 0  */
    uint16_t win_start_min;      /*                                         DEFAULT 0  */
    uint16_t win_end_min;        /* == start => window unused               DEFAULT 0  */
    uint16_t min_gap_min;        /* per-rule gap                            DEFAULT 0  */
    uint16_t budget_s;           /* per-rule pump-seconds/day; 0 = none     DEFAULT 0  */

    uint8_t  cond_flags;         /* PP_WP_COND_*                            DEFAULT 0  */
    uint8_t  moist_below_pct;    /* "dry" threshold                         DEFAULT 0  */
    uint8_t  moist_stop_pct;     /* soak stop-at-wet target                 DEFAULT 100 */
    uint8_t  flags;              /* PP_WP_RF_*                              DEFAULT 0  */

    uint16_t moist_max_age_min;  /* 0 = inherit program.moist_max_age_min   DEFAULT 0  */
    uint16_t pulse_s;            /* clamped to max_runtime_s when it runs   DEFAULT 0  */
    uint16_t soak_s;             /* wait between soak pulses                DEFAULT 0  */
    uint8_t  max_pulses;         /* 1..PP_WP_MAX_PULSES_CEIL                DEFAULT 0  */
    uint8_t  _rsv[3];            /* keep the struct 32 B and 2-byte aligned            */
} pp_wp_rule_t;

/* ---- a profile: a selector plus a scale, not a second copy of the program ---- */
typedef struct __attribute__((packed)) {
    char     name[12];           /* cosmetic; web/JSON only            DEFAULT ""      */
    uint16_t daily_budget_s;     /* 0 = inherit the program budget     DEFAULT 0       */
    uint8_t  scale_pct;          /* scales pulses + budgets, 10..250   DEFAULT 100     */
                                 /* (uint8 caps this at 250; 2.5x is plenty)         */
    uint8_t  flags;              /*                                    DEFAULT 0       */
} pp_wp_profile_t;

/* ---- the whole program: 352 bytes ---- */
typedef struct __attribute__((packed)) {
    uint32_t magic;                  /* PP_WP_MAGIC                                    */
    uint16_t version;                /* PP_WP_VERSION                                  */
    uint16_t size;                   /* sizeof(pp_wp_program_t) — layout self-check    */

    uint8_t  automation_enabled;     /* mirrors the EP11 On/Off      DEFAULT 0 (OFF)   */
    uint8_t  active_profile;         /* 0..PP_WP_MAX_PROFILES-1      DEFAULT 0         */
    uint8_t  rule_count;             /* informational only           DEFAULT 0         */
    uint8_t  flags;                  /* PP_WP_PF_*                   DEFAULT 0         */

    uint16_t daily_budget_s;         /* device-wide pump-seconds/day DEFAULT 120       */
    uint8_t  daily_max_runs;         /* device-wide starts/day       DEFAULT 6         */
    uint8_t  _pad0;
    uint16_t global_min_gap_min;     /* between ANY two auto cycles  DEFAULT 30        */
    uint16_t moist_max_age_min;      /* global staleness limit       DEFAULT 180 (3 h) */

    uint8_t  fallback_enabled;       /*                              DEFAULT 0 (OFF)   */
    uint8_t  fallback_rule;          /* slot used as the fallback    DEFAULT last slot */
    uint16_t fallback_after_min;     /*                              DEFAULT 1440      */

    int16_t  tz_offset_min;          /* only for UTC clock sources   DEFAULT 0         */
    uint16_t boot_grace_s;           /* no automation after boot for DEFAULT 120       */

    pp_wp_profile_t profile[PP_WP_MAX_PROFILES];   /*  64 B */
    pp_wp_rule_t    rule[PP_WP_MAX_RULES];         /* 256 B */
    uint32_t        crc32;                         /* over everything above            */
} pp_wp_program_t;

/* Layout is a persistence contract: a silent change would make every deployed device
 * fall back to defaults (size mismatch) and lose its program. */
_Static_assert(sizeof(pp_wp_rule_t) == 32,     "watering rule layout changed");
_Static_assert(sizeof(pp_wp_profile_t) == 16,  "watering profile layout changed");
_Static_assert(sizeof(pp_wp_program_t) == 352, "watering program layout changed");

/* ---- validation results ---- */
typedef enum {
    PP_WP_OK = 0,
    PP_WP_ERR_TOD_RANGE,        /* tod_min > 1439 / window minute out of range         */
    PP_WP_ERR_NO_DAYS,          /* TIME_OF_DAY trigger with an empty dow_mask          */
    PP_WP_ERR_NO_PERIOD,        /* EVERY_N_MIN trigger with every_min == 0             */
    PP_WP_ERR_NO_PULSE,         /* an action that waters with pulse_s == 0             */
    PP_WP_ERR_PULSES_RANGE,     /* max_pulses 0 or > ceiling for a SOAK action         */
    PP_WP_ERR_NO_HYSTERESIS,    /* moist_stop_pct <= moist_below_pct -> oscillation    */
    PP_WP_ERR_NO_SOAK,          /* SOAK action with soak_s == 0                        */
    PP_WP_ERR_TRIGGER_RANGE,
    PP_WP_ERR_ACTION_RANGE,
    PP_WP_ERR_PROFILE_RANGE,
    PP_WP_ERR_SCALE_RANGE,
} pp_wp_err_t;

const char *pp_wp_err_str(pp_wp_err_t e);

/* ---- lifecycle ---------------------------------------------------------------------
 * Load the program from NVS. On a missing blob, the one-time migration seeds rule 0 from
 * the legacy interval settings but leaves it DISABLED; on a corrupt blob everything falls
 * back to the all-off defaults. Safe to call once, early, from plant_pump_init(). */
esp_err_t pp_wp_init(const pump_settings_t *legacy);

/* Fill *out with the all-off factory program (does not touch NVS or the live copy). */
void pp_wp_defaults(pp_wp_program_t *out);

/* Validate a whole program / a single rule. `bad_rule` (may be NULL) gets the offending
 * index. A rule that is disabled, or has action NONE, is always valid — "off" is legal. */
pp_wp_err_t pp_wp_validate(const pp_wp_program_t *p, uint8_t *bad_rule);
pp_wp_err_t pp_wp_validate_rule(const pp_wp_rule_t *r);

/* ---- access ----
 * Readers get a copy: the engine must never observe a half-edited program. Writers
 * validate first, bump the serial, notify, and schedule a debounced flash write, so a
 * Zigbee attribute write never blocks the stack task on flash. */
void      pp_wp_get(pp_wp_program_t *out);
esp_err_t pp_wp_put(const pp_wp_program_t *in, uint8_t *bad_rule);
esp_err_t pp_wp_rule_get(uint8_t idx, pp_wp_rule_t *out);
esp_err_t pp_wp_rule_put(uint8_t idx, const pp_wp_rule_t *r);

/* Monotonic counter, bumped on every accepted write. Lets a transport (or a web UI)
 * notice that someone else edited the program. */
uint32_t pp_wp_serial(void);

/* Called after every accepted write, with the new serial. Used by the engine to reload
 * its snapshot. Single subscriber is enough today. */
typedef void (*pp_wp_change_cb_t)(uint32_t serial);
void pp_wp_register_change_cb(pp_wp_change_cb_t cb);

/* Force any pending debounced write to flash now (e.g. before a deliberate reboot). */
esp_err_t pp_wp_flush(void);

/* Convenience used by the Zigbee/On-Off path and the engine. */
bool      pp_wp_automation_enabled(void);
esp_err_t pp_wp_set_automation_enabled(bool en);
