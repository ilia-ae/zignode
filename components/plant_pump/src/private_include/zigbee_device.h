/*
 * zigbee_device.h — Zigbee stack, endpoints/clusters, action handler, reporting, OTA.
 * Classic esp_zb_* API (esp-zigbee-lib 1.6.x). Role = Router (ZCZR) by default.
 * See docs/DESIGN.md §3 for the endpoint/cluster contract.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* ---- Endpoints ---- */
#define EP_PUMP        10   /* On/Off Output: main pump                         */
#define EP_AUTOWATER   11   /* On/Off Output: enable interval/moisture auto-water */
#define EP_SOIL        13   /* Relative Humidity Measurement: soil moisture %   */
/* (EP 12 was a binary Mode endpoint; pump mode is now the 3-way 0x0009 config attr) */

/* ---- Custom config cluster (on EP_PUMP) — a PLAIN custom cluster, NOT manufacturer-
 * specific: attributes carry no manufacturer code, so the Z2M converter must omit it too.
 * PUMP_MANUF_CODE is used ONLY as the OTA image manufacturer id, never for this cluster. ---- */
#define PUMP_CFG_CLUSTER_ID   0xFC00
#define PUMP_MANUF_CODE       0x131B   /* OTA image manufacturer id only */

#define ATTR_MAX_RUNTIME_S    0x0000  /* u16 */
#define ATTR_MIN_OFF_TIME_S   0x0001  /* u16 */
#define ATTR_DRY_THRESHOLD    0x0002  /* u8  */
#define ATTR_WET_THRESHOLD    0x0003  /* u8  */
#define ATTR_AUTO_INTERVAL_S  0x0004  /* u32 */
#define ATTR_AUTO_DURATION_S  0x0005  /* u16 */
#define ATTR_MOIST_RAW_AIR    0x0006  /* u16 */
#define ATTR_MOIST_RAW_WATER  0x0007  /* u16 */
#define ATTR_STATUS_FLAGS     0x0008  /* u8, read-only */
#define ATTR_PUMP_MODE        0x0009  /* u8: 0=relay, 1=transistor, 2=both (default) */
#define ATTR_IR_NEC           0x000A  /* u32: write (address<<16)|command -> transmit a NEC IR frame */
#define ATTR_EVTLOG_COUNT     0x000B  /* u16, RO: number of stored events */
#define ATTR_EVTLOG_SELECT    0x000C  /* u16, RW: write index i (0=oldest) to select an event */
#define ATTR_EVTLOG_ENTRY     0x000D  /* u32, RO: (type<<24)|(boot<<16)|arg of the selected event */
#define ATTR_EVTLOG_TIME      0x000E  /* u32, RO: uptime_s of the selected event */

/* Start the Zigbee task (creates endpoints, registers handlers, starts the stack). */
esp_err_t pp_zigbee_device_start(void);

/* Push attribute updates so HA/Z2M reflect device-initiated changes
 * (button press, auto-water, max-runtime cutoff, moisture reading). */
void pp_zigbee_report_pump(bool on, uint8_t flags);
void pp_zigbee_report_auto(bool enabled);
void pp_zigbee_report_moisture(int percent);

/* Leave the Zigbee network, erase zb_storage, and reboot (button long-press / reset). */
void pp_zigbee_factory_reset(void);
