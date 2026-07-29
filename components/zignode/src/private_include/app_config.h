/*
 * app_config.h — compile-time defaults for the zignode firmware.
 * Runtime values are persisted in NVS (see nvs_store.h) and tunable over
 * Zigbee (custom cluster 0xFC00). These are only the first-boot defaults.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

/* ---- Actuator ---- */
/* Which driver the pump is wired to (Kconfig choice; NVS overrides it at runtime). A Kconfig bool
 * that is 'n' is not defined at all, so these must be tested by the preprocessor. */
#if CONFIG_ZIGNODE_PUMP_MODE_RELAY
#define DEFAULT_PUMP_MODE            PUMP_MODE_RELAY
#elif CONFIG_ZIGNODE_PUMP_MODE_TRANSISTOR
#define DEFAULT_PUMP_MODE            PUMP_MODE_TRANSISTOR
#else
#define DEFAULT_PUMP_MODE            PUMP_MODE_BOTH   /* drive both G1+G2; single modes free a pin for moisture */
#endif

/* ---- Safety ---- */
#define DEFAULT_MAX_RUNTIME_S        300u    /* hard auto-off after this many seconds ON      */
#define HARD_MAX_RUNTIME_CEILING_S   3600u   /* firmware NEVER runs longer than this, ever    */
#define DEFAULT_MIN_OFF_TIME_S       30u     /* rest between a stop and the next start        */

/* ---- Auto-watering (interval-based; time-of-day is delegated to Home Assistant) ---- */
#define DEFAULT_AUTO_ENABLED         false
#define DEFAULT_AUTO_INTERVAL_S      3600u   /* re-evaluate / auto-run cadence                */
#define DEFAULT_AUTO_DURATION_S      20u     /* per auto-run pump duration                    */
#define DEFAULT_DRY_THRESHOLD_PCT    30u     /* start auto-water when moisture < this         */
#define DEFAULT_WET_THRESHOLD_PCT    60u     /* stop  auto-water when moisture > this (>dry)  */

/* ---- Moisture sensor (capacitive: dry -> high raw, wet -> low raw) ---- */
#define DEFAULT_MOISTURE_ENABLED     true
#define DEFAULT_MOIST_RAW_AIR        3000u   /* raw ADC in air / bone-dry  (~0 %)   */
#define DEFAULT_MOIST_RAW_WATER      1200u   /* raw ADC fully saturated    (~100 %) */
#define MOISTURE_SAMPLES             48      /* averaged samples per reading        */
#define MOISTURE_FAULT_RAW_LO        50      /* below this = shorted/disconnected -> fault */
#define MOISTURE_FAULT_RAW_HI        4050    /* above this = open/disconnected  -> fault   */

/* ---- Button ---- */
#define BUTTON_LONGPRESS_MS          3000    /* >= this held  -> factory reset / network leave */
#define BUTTON_DOUBLECLICK_MS        280     /* two presses within this -> toggle auto-water.
                                              * Single-press acts after this window closes, so
                                              * keep it short for a snappy on/off toggle.       */
#define BUTTON_DEBOUNCE_MS           30

/* ---- Zigbee reporting ---- */
#define REPORT_MIN_INTERVAL_S        1
#define REPORT_MAX_INTERVAL_S        15      /* heartbeat report cadence for moisture/state.
                                              * Mains router (never sleeps) -> frequent reports
                                              * are free; lower this further if you want. */
