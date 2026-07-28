/*
 * watering_engine.h — evaluates the watering program and drives the pump.
 *
 * Replaces the old interval scheduler. It owns exactly one decision: "should a watering
 * cycle start / continue / stop right now". It never touches GPIO — every start goes
 * through zn_pump_run_for(), so the max-runtime watchdog, the min-off cooldown and the
 * dry-run gate all still apply, unchanged.
 *
 * Hard rules:
 *   - Manual always wins. The engine only starts when the pump is idle, and it never stops
 *     a run it does not own (checked via zn_pump_run_source()/zn_pump_run_seq()).
 *   - Fail CLOSED on moisture: a rule that references soil moisture and has no FRESH
 *     reading is skipped, never treated as "dry".
 *   - Budgets are persisted, so a reboot cannot hand out a fresh daily allowance.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Where a moisture reading came from. Freshest valid sample wins; ties prefer the local
 * probe (it is physically in this pot). */
typedef enum {
    ZN_MSRC_LOCAL_ADC = 0,   /* on-board sensor (H2 only, and only in a single-pin mode) */
    ZN_MSRC_EXT_WRITE = 1,   /* Home Assistant wrote it into the 0xFC00 cluster          */
    ZN_MSRC_ZB_BOUND  = 2,   /* a Zigbee sensor bound straight to us (future)            */
    ZN_MSRC__COUNT
} zn_msrc_t;

/* Engine state, exposed for the LED / diagnostics. */
typedef enum {
    ZN_WE_IDLE = 0,
    ZN_WE_PULSING,        /* our pulse is running                                   */
    ZN_WE_SOAKING,        /* waiting between soak pulses                            */
    ZN_WE_MANUAL_YIELD,   /* the pump is on but not ours -> stand down               */
} zn_we_state_t;

/* Why the engine did nothing (most recent veto), for HA diagnostics. */
typedef enum {
    ZN_WE_VETO_NONE = 0,
    ZN_WE_VETO_AUTOMATION_OFF,
    ZN_WE_VETO_BOOT_GRACE,
    ZN_WE_VETO_PUMP_BUSY,
    ZN_WE_VETO_NO_RULE,          /* no rule enabled / in profile / with an action    */
    ZN_WE_VETO_NOT_DUE,
    ZN_WE_VETO_NO_CLOCK,         /* time-of-day rule but no wall clock yet           */
    ZN_WE_VETO_MOIST_STALE,      /* THE fail-closed refusal                         */
    ZN_WE_VETO_MOIST_NOT_DRY,
    ZN_WE_VETO_MIN_GAP,
    ZN_WE_VETO_BUDGET_DAY,
    ZN_WE_VETO_BUDGET_RULE,
    ZN_WE_VETO_MAX_RUNS,
    ZN_WE_VETO_BLOCKED,          /* zn_pump_run_for() refused (cooldown / dry-run)   */
} zn_we_veto_t;

/* Start the engine task. Call after zn_wp_init() and the pump core. */
esp_err_t zn_we_init(void);

/* Publish a moisture reading (percent 0..100, or < 0 = invalidate this source). */
void zn_we_publish_moisture(zn_msrc_t src, int percent);

/* The value the engine would use right now: percent, or -1 if nothing is fresh. */
int  zn_we_effective_moisture(uint8_t *age_min, zn_msrc_t *src);

/* Master switch (mirrors the EP11 On/Off and the program's automation_enabled). */
void zn_we_set_enabled(bool en);
bool zn_we_is_enabled(void);

/* Run one rule now, ignoring its trigger but honouring EVERY safety gate. 0xFF = abort
 * the current cycle. */
esp_err_t zn_we_run_rule_now(uint8_t rule_idx);

/* Diagnostics for the Zigbee/HA surface. */
zn_we_state_t zn_we_state(void);
zn_we_veto_t  zn_we_last_veto(void);
uint16_t      zn_we_today_run_s(void);
uint8_t       zn_we_today_runs(void);

/* Fired when the engine enters/leaves a watering cycle (LED hint + event log). */
typedef void (*zn_we_state_cb_t)(bool watering);
void zn_we_register_state_cb(zn_we_state_cb_t cb);
