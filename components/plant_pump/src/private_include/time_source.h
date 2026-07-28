/*
 * time_source.h — a wall clock from whichever source this board actually has.
 *
 * The watering program can schedule "06:00 on weekdays", and until now the engine refused
 * every such rule with PP_WE_VETO_NO_CLOCK because nothing ever set the clock. Two providers
 * fix that, and the device uses whichever it can get:
 *
 *   SNTP    — ESP32-C6 only, and only while Wi-Fi is up. Accurate, and with the station
 *             permanently connected it re-syncs on its own.
 *   ZCL Time — both boards. The coordinator almost certainly knows the time (Zigbee2MQTT
 *             answers the Time cluster), and this is the ONLY source an H2 has.
 *
 * Precedence is SNTP when it is fresh, otherwise Zigbee — not because Zigbee is unreliable but
 * because a Zigbee round trip carries seconds of jitter that SNTP does not, and a schedule
 * that fires a few seconds late is fine while one that drifts is not.
 *
 * Degradation is the point: with no source at all, time-of-day rules stay refused (never
 * approximated from uptime — watering at "roughly the right hour" is worse than not watering)
 * while interval, moisture and on-demand rules keep working exactly as before.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    PP_TIME_NONE   = 0,   /* no clock — time-of-day rules refuse to run */
    PP_TIME_ZIGBEE = 1,
    PP_TIME_SNTP   = 2,
    PP_TIME_RTC    = 3,   /* battery-backed PCF8563 — fallback that seeds the clock at cold boot */
} pp_time_src_t;

/* Sets the timezone from CONFIG_PLANT_PUMP_TZ and arms both providers. Safe to call on a board
 * without Wi-Fi: it simply has one provider fewer. */
esp_err_t pp_time_init(void);

/* Local time of day. Returns false when there is no clock, which is what the engine turns into
 * PP_WE_VETO_NO_CLOCK. `dow_bit` is the bit for today in a rule's dow_mask (bit0 = Monday). */
bool pp_time_of_day(uint16_t *minutes_past_midnight, uint8_t *dow_bit);

pp_time_src_t pp_time_source(void);

/* Telemetry. `last_offset_s` is how far the newest reading was from the clock we already had —
 * i.e. observed drift or disagreement between the two sources, which is the number that tells
 * you whether the Zigbee clock is worth anything. `utc_offset_s` is the timezone offset in
 * effect. Any pointer may be NULL. */
void pp_time_stats(uint32_t *zb_syncs, uint32_t *sntp_syncs,
                   int32_t *last_offset_s, int32_t *utc_offset_s);
uint32_t      pp_time_age_s(void);        /* seconds since the last successful sync */

/* Called by the Zigbee layer when the coordinator answers a Time-cluster read.
 * `zb_utc` is the ZCL Time attribute: seconds since 2000-01-01T00:00:00Z. */
void pp_time_from_zigbee(uint32_t zb_utc);

/* Seed the clock from the hardware RTC at boot (Unix seconds). Lowest precedence: it only takes
 * when nothing else has set the clock, and a later SNTP/Zigbee sync overrides it. Implausible
 * values are ignored. */
void pp_time_from_rtc(uint32_t unix_s);

/* Persist a good wall-clock time (Unix seconds) to the battery-backed RTC. Weak no-op unless the
 * RTC module is built; time_source calls it whenever it adopts an SNTP or Zigbee time, so the
 * coin cell stays accurate for the next cold boot. */
void pp_rtc_write(uint32_t unix_s);

/* Ask the coordinator for the time. Called after joining and on a slow timer; a no-op until
 * the stack is up. Implemented in zigbee_device.c, declared here so the time module owns the
 * schedule rather than scattering it. */
void pp_time_request_zigbee(void);
