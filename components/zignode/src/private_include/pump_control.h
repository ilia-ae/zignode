/*
 * pump_control.h — the single, safety-owning choke-point for the pump.
 *
 * Invariants (see docs/DESIGN.md §2):
 *   - Boot-safe OFF is established by zn_pump_control_init() before radios start.
 *   - zn_pump_set() is the ONLY function that ever drives G1/G2 to energize the load.
 *   - Exactly one actuator is ever driven; the other pin is parked at its OFF level.
 *   - Every ON arms a hard max-runtime watchdog; min-off cooldown + dry-run gate apply.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    PUMP_MODE_RELAY      = 0,   /* drive G2 active-LOW only  (G1 parked off; frees G1 for moisture) */
    PUMP_MODE_TRANSISTOR = 1,   /* drive G1 active-HIGH only (G2 parked off; frees G2 for moisture) */
    PUMP_MODE_BOTH       = 2,   /* drive BOTH G1+G2 together — "universal": whichever driver is wired
                                 * actuates the pump. No free Grove pin, so moisture is auto-disabled. */
} pump_mode_t;

/* Read-only status flags (custom cluster 0xFC00 attr 0x0008). */
#define PUMP_FLAG_PUMPING        (1u << 0)
#define PUMP_FLAG_DRYRUN_BLOCK   (1u << 1)   /* start refused: sensor fault / no water   */
#define PUMP_FLAG_SENSOR_FAULT   (1u << 2)   /* moisture read invalid                     */
#define PUMP_FLAG_MAXRUN_TRIPPED (1u << 3)   /* last stop was a hard max-runtime cutoff   */
#define PUMP_FLAG_COOLDOWN       (1u << 4)   /* start refused: min-off cooldown active     */
#define PUMP_FLAG_INHIBITED      (1u << 5)   /* start refused: maintenance lock (OTA)     */

/* Reason codes returned by zn_pump_set() when a start is refused. */
/* Returns ESP_OK, or ESP_ERR_INVALID_STATE when blocked (check zn_pump_status_flags()). */

/* First hardware call in app_main. Parks both pins OFF (G2=HIGH, G1=LOW) and
 * latches the pump OFF. Idempotent. Must run before Zigbee/NVS init. */
esp_err_t zn_pump_control_init(void);

/* Select actuator mode: forces both pins OFF, then arms the selected driver.
 * Pure (no NVS, no cross-module calls): the CALLER persists the choice via
 * nvs_store and calls zn_moisture_on_mode_change(mode). */
esp_err_t zn_pump_set_mode(pump_mode_t mode);
pump_mode_t zn_pump_get_mode(void);

/* THE choke-point. Honors mutual-exclusion, min-off cooldown and dry-run gate,
 * and (re)arms/cancels the max-runtime watchdog. */
/* Who started the run that is currently ON. Lets the automation engine tell its own pulse
 * apart from a manual/HA run and never stop a run it does not own — the previous
 * "!pump_is_on()" guard had a whole tick of blind spot. */
typedef enum {
    PUMP_SRC_NONE   = 0,
    PUMP_SRC_MANUAL = 1,   /* button or a Zigbee On/Off command -> bypasses min-off  */
    PUMP_SRC_AUTO   = 2,   /* the watering engine -> min-off cooldown enforced       */
} pump_src_t;

pump_src_t zn_pump_run_source(void);

/* Incremented on every OFF->ON transition, so a caller can pin "the run I started". */
uint32_t   zn_pump_run_seq(void);

esp_err_t zn_pump_set(bool on);
bool zn_pump_is_on(void);

/* Turn on and auto-off after run_s seconds (clamped to max_runtime_s). `manual` marks a
 * human-initiated dose (web "Run N s"): like the ON button it bypasses the min-off cooldown and
 * is tagged PUMP_SRC_MANUAL, so pressing it twice in a row is not refused. The engine passes
 * manual=false so an automatic pulse still honours the cooldown and cannot rapid-cycle the motor.
 * The hard max-runtime watchdog, the dry-run gate and the OTA inhibit apply either way.
 *
 * Called while the pump is already ON it RE-TIMES the live run instead of starting a second one,
 * but only within what is left of the max-runtime cap counted from the original OFF->ON. That
 * bound is the reason a caller may hand this an untrusted trigger: repeating it cannot walk a run
 * past the cap, it can only shorten what remains. */
esp_err_t zn_pump_run_for(uint16_t run_s, bool manual);

/* Runtime config setters (caller persists via nvs_store). max_runtime clamped to
 * HARD_MAX_RUNTIME_CEILING_S; 0 means "use the compiled ceiling". */
void     zn_pump_set_max_runtime_s(uint16_t s);
uint16_t zn_pump_get_max_runtime_s(void);
void     zn_pump_set_min_off_time_s(uint16_t s);

/* Seconds the current run has been going (0 if OFF) — for the live timer on the panel. */
uint16_t zn_pump_elapsed_s(void);

/* Seconds remaining on the current timed run / max-runtime (0 if OFF). */
uint16_t zn_pump_remaining_s(void);

/* Lifetime pump-seconds, persisted across reboots. Multiplied by the pump's rated power
 * (CONFIG_ZIGNODE_POWER_MW) this is the only honest energy figure the device can give:
 * there is no current sensor on the board, so anything else would be invention. */
uint32_t zn_pump_total_run_s(void);

/* Pump-seconds today from EVERY source — manual button, Home Assistant, and automation alike.
 * Deliberately NOT the same number as zn_we_today_run_s(), which counts automation only because
 * it backs the daily safety budget: manual doses must not consume the allowance that scheduled
 * watering depends on. Use THIS one wherever a human reads "today", and the engine's one only
 * when showing budget consumption. RAM-only; reset by zn_pump_reset_day_total(). */
uint32_t zn_pump_today_all_s(void);

/* Called by the watering engine when its daily window rolls, so there is exactly one authority
 * on when "today" ends rather than two clocks that can drift apart. */
void zn_pump_reset_day_total(void);

/* Current status-flag bitmask. */
uint8_t  zn_pump_status_flags(void);

/* Dry-run / water-available gate, driven by the moisture module.
 * permitted=false blocks new starts (and can force OFF if force_off=true). */
void zn_pump_set_run_permitted(bool permitted, bool force_off);

/* Maintenance lock: refuse EVERY start — manual included — until it is lifted.
 *
 * Deliberately separate from the dry-run gate above: two independent reasons to refuse must
 * not clobber each other's flag bits, and this one outranks even a button press. The only
 * user today is the OTA download: rebooting into a new image with the pump latched on would
 * water the plant for as long as the reboot takes, and the relay path is driven active-LOW,
 * so a reset floats that line instead of pulling it off.
 *
 * `why` is kept for the log line only; pass a string literal. Nesting is NOT supported — the
 * caller that locks is the caller that unlocks. */
void zn_pump_inhibit(bool inhibit, const char *why);
bool zn_pump_is_inhibited(void);

/* State-change callback (fires on every ON/OFF transition) for LED + Zigbee report. */
typedef void (*pump_state_cb_t)(bool on, uint8_t flags);
void zn_pump_register_state_cb(pump_state_cb_t cb);
