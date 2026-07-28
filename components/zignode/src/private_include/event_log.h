/*
 * event_log.h — a bounded, wear-safe persistent ring of device events.
 *
 * Fixed-capacity ring (oldest overwritten -> can NEVER fill up) held in RAM and
 * mirrored to a DEDICATED nvs partition ("evtlog") with debounced writes (rate-limited
 * -> can NEVER wear the flash out). Survives reboots. Dumped to the console at boot
 * and readable over Zigbee (custom cluster 0xFC00, attrs 0x000B..0x000E cursor).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    EVT_BOOT          = 1,   /* arg = esp_reset_reason()      */
    EVT_PUMP_ON       = 2,   /* arg = pump status flags       */
    EVT_PUMP_OFF      = 3,   /* arg = pump status flags       */
    EVT_AUTO_START    = 4,   /* arg = 0 (auto-water pulse)    */
    EVT_AUTO_STOP     = 5,   /* arg = 0                        */
    EVT_MODE_CHANGE   = 6,   /* arg = new pump mode (0/1/2)   */
    EVT_IR_SENT       = 7,   /* arg = NEC command             */
    EVT_FACTORY_RESET = 8,   /* arg = 0                        */
    EVT_FAULT         = 9,   /* arg = pump status flags       */
    EVT_OTA           = 10,  /* arg = ZN_OTA_EVT_* below      */
} event_type_t;

/* arg values for EVT_OTA. Kept in the log because an update that goes wrong is exactly the
 * thing you cannot debug over a link that is no longer there. */
#define ZN_OTA_EVT_REFUSED    1   /* download declined: the pump was running          */
#define ZN_OTA_EVT_START      2   /* download accepted, pump locked                    */
#define ZN_OTA_EVT_APPLYING   3   /* image written and selected, about to reboot        */
#define ZN_OTA_EVT_ABORTED    4   /* coordinator aborted / errored, lock released       */
#define ZN_OTA_EVT_STALLED    5   /* no progress within the stall timeout, lock released */
#define ZN_OTA_EVT_CONFIRMED  6   /* new image passed the health gate (no rollback)     */
#define ZN_OTA_EVT_UNCONFIRMED 7  /* confirmed on the fallback timer, never joined      */

typedef struct __attribute__((packed)) {
    uint32_t uptime_s;   /* seconds since the boot that produced the event */
    uint8_t  type;       /* event_type_t                                    */
    uint8_t  boot;       /* low byte of the boot counter (orders reboots)   */
    uint16_t arg;        /* event-specific payload                          */
} event_rec_t;           /* 8 bytes */

/* Init the evtlog nvs partition, load the persisted ring, record a BOOT event
 * (with the reset reason), dump the log to the console, and persist. */
esp_err_t zn_event_log_init(void);

/* Append an event (non-blocking: RAM write + debounced flash flush). Safe from any task. */
void      zn_event_log_add(uint8_t type, uint16_t arg);

/* Number of stored events (0..capacity). */
uint16_t  zn_event_log_count(void);

/* Copy event at ring index (0 = oldest) into *out. Returns false if out of range. */
bool      zn_event_log_get(uint16_t index, event_rec_t *out);

/* Print the whole log to the console (ESP_LOG). */
void      zn_event_log_dump(void);
