/*
 * time_source.h — a wall clock from whichever source this board actually has.
 *
 * The watering program can schedule "06:00 on weekdays", and until now the engine refused
 * every such rule with ZN_WE_VETO_NO_CLOCK because nothing ever set the clock. Two providers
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
    ZN_TIME_NONE   = 0,   /* no clock — time-of-day rules refuse to run */
    ZN_TIME_ZIGBEE = 1,
    ZN_TIME_SNTP   = 2,
    ZN_TIME_RTC    = 3,   /* battery-backed PCF8563 — fallback that seeds the clock at cold boot */
} zn_time_src_t;

/* Sets the timezone from CONFIG_ZIGNODE_TZ and arms both providers. Safe to call on a board
 * without Wi-Fi: it simply has one provider fewer. */
esp_err_t zn_time_init(void);

/* Local time of day. Returns false when there is no clock, which is what the engine turns into
 * ZN_WE_VETO_NO_CLOCK. `dow_bit` is the bit for today in a rule's dow_mask (bit0 = Monday). */
bool zn_time_of_day(uint16_t *minutes_past_midnight, uint8_t *dow_bit);

zn_time_src_t zn_time_source(void);

/* Telemetry. `last_offset_s` is how far the newest reading was from the clock we already had —
 * i.e. observed drift or disagreement between the two sources, which is the number that tells
 * you whether the Zigbee clock is worth anything. `utc_offset_s` is the timezone offset in
 * effect. Any pointer may be NULL. */
void zn_time_stats(uint32_t *zb_syncs, uint32_t *sntp_syncs,
                   int32_t *last_offset_s, int32_t *utc_offset_s);
uint32_t      zn_time_age_s(void);        /* seconds since the last successful sync */

/* Called by the Zigbee layer when the coordinator answers a Time-cluster read.
 * `zb_utc` is the ZCL Time attribute: seconds since 2000-01-01T00:00:00Z. */
void zn_time_from_zigbee(uint32_t zb_utc);

/* Seed the clock from the hardware RTC at boot (Unix seconds). Lowest precedence: it only takes
 * when nothing else has set the clock, and a later SNTP/Zigbee sync overrides it. Implausible
 * values are ignored. */
void zn_time_from_rtc(uint32_t unix_s);

/* Persist a good wall-clock time (Unix seconds) to the battery-backed RTC. Weak no-op unless the
 * RTC module is built; time_source calls it whenever it adopts an SNTP or Zigbee time, so the
 * coin cell stays accurate for the next cold boot. */
void zn_rtc_write(uint32_t unix_s);

/* Is the backup cell keeping time? The chip's VL flag answers it directly: VL set means the RTC
 * lost power since it was last written, VL clear means it did not. Surfaced because the only other
 * evidence is one log line at boot, and "did my coin cell work" is the first thing anyone asks
 * after fitting one — it should not require a serial console to answer. */
typedef enum {
    ZN_RTC_ABSENT  = 0,   /* no PCF8563 answered — not built, or not wired          */
    ZN_RTC_LOST    = 1,   /* present, VL set: battery dead/absent, time not retained */
    ZN_RTC_HOLDING = 2,   /* present, VL clear: time survived — the cell is working  */
} zn_rtc_state_t;

zn_rtc_state_t zn_rtc_state(void);

/* Ask the coordinator for the time. Called after joining and on a slow timer; a no-op until
 * the stack is up. Implemented in zigbee_device.c, declared here so the time module owns the
 * schedule rather than scattering it. */
void zn_time_request_zigbee(void);

/* Apply the timezone. Called from the init prologue rather than from the time module, because the
 * RTC (CORE band) seeds the clock before the time module (RADIO band) would run — so the zone has
 * to be in place first or that first reading is interpreted in the wrong one. */
void zn_time_init_tz(void);

/* The POSIX TZ string currently in effect (never NULL). */
const char *zn_time_tz(void);

/* Set the timezone at runtime and persist it. A POSIX TZ string, NOT an offset — an offset
 * cannot express daylight saving, so a 06:00 watering rule would drift by an hour twice a year
 * anywhere that observes it. Mind the INVERTED sign: Dubai (UTC+4) is "GST-4", Berlin is
 * "CET-1CEST,M3.5.0,M10.5.0/3". Applied immediately; `CONFIG_ZIGNODE_TZ` is only the default. */
esp_err_t zn_time_set_tz(const char *tz);
