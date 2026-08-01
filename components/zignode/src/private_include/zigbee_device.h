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

/* ---- watering engine: moisture ingest + diagnostics (0x0010..) ----
 * 0x000F is deliberately left as a gap between the v1 attributes and the engine block. */
#define ATTR_EXT_MOISTURE     0x0010  /* u8, RW: HA writes 0..100, or 0xFF = invalidate  */
#define ATTR_MOIST_AGE_MIN    0x0011  /* u8, RO: age of the effective value; 0xFF = none */
#define ATTR_MOIST_EFFECTIVE  0x0012  /* u8, RO: what the engine would use; 0xFF = none  */
#define ATTR_MOIST_SOURCE     0x0013  /* u8, RO: 0=local ADC, 1=HA write, 2=bound sensor */
#define ATTR_ENGINE_STATE     0x0014  /* u8, RO: zn_we_state_t                           */
#define ATTR_ENGINE_VETO      0x0015  /* u8, RO: why nothing happened (zn_we_veto_t)     */
#define ATTR_TODAY_RUN_S      0x0016  /* u16, RO: automation pump-seconds used today     */
#define ATTR_TODAY_RUNS       0x0017  /* u8, RO: automation cycles started today         */

/* u16, write-only: run the pump for N seconds and stop BY ITSELF; 0 = ZIGNODE_ZB_PULSE_S.
 *
 * This exists because on/off over a mesh is the wrong shape for a pump. An ON that depends on a
 * later OFF arriving puts the water on the network's reliability: a coordinator restart, a rejoin,
 * a lost route or a wedged bridge and the pump is still running with nothing left to stop it. A
 * pulse carries its own end — once the device has it, the network can disappear entirely and the
 * pump still stops.
 *
 * Writing again while running EXTENDS by that many seconds rather than restarting, and the total
 * is still bounded by ATTR_MAX_RUNTIME_S measured from the original OFF->ON. So repeat presses add
 * water and can never add unbounded water; a stuck automation writing every second cannot walk the
 * run past the cap. See zn_pump_run_for(). */
#define ATTR_PUMP_PULSE_S     0x0018

/* ---- watering program: global limits (0x0020..) ---- */
#define ATTR_DAILY_BUDGET_S   0x0020  /* u16, RW */
#define ATTR_DAILY_MAX_RUNS   0x0021  /* u8,  RW */
#define ATTR_GLOBAL_MIN_GAP   0x0022  /* u16, RW: minutes between ANY two auto cycles    */
#define ATTR_MOIST_MAX_AGE    0x0023  /* u16, RW: minutes before a reading is stale      */
#define ATTR_ACTIVE_PROFILE   0x0024  /* u8,  RW: 0..3                                   */
#define ATTR_PROGRAM_FLAGS    0x0025  /* u8,  RW: bit0 = ALLOW_NO_MOISTURE (fail-open!)  */
#define ATTR_BOOT_GRACE_S     0x0026  /* u16, RW */
#define ATTR_PROGRAM_SERIAL   0x0027  /* u32, RO: ++ on every accepted program write     */

/* ---- rule editor: a CURSOR over the rule table (0x0030..) ----
 * Write rule_select = i to load rule i into a STAGING copy (all fields below refresh to
 * its values). Field writes mutate staging only — the live program and the running engine
 * are untouched. Write rule_commit = 1 to validate + store, 2 to discard, 3 to clear the
 * slot. Without staging, a 20-attribute edit would let the engine act on a half-written
 * rule. Same cursor idea as the event log, but writable, hence the explicit commit. */
#define ATTR_RULE_SELECT      0x0030  /* u8,  RW: which rule the fields below refer to   */
#define ATTR_RULE_ENABLED     0x0031  /* u8,  RW */
#define ATTR_RULE_TRIGGER     0x0032  /* u8,  RW: 0=off 1=time-of-day 2=every-N 3=moist 4=on-demand */
#define ATTR_RULE_ACTION      0x0033  /* u8,  RW: 0=none 1=pulse 2=soak */
#define ATTR_RULE_PROFILES    0x0034  /* u8,  RW: profile bitmask */
#define ATTR_RULE_TOD_MIN     0x0035  /* u16, RW: local minutes past midnight */
#define ATTR_RULE_DOW_MASK    0x0036  /* u8,  RW: bit0=Mon .. bit6=Sun */
#define ATTR_RULE_EVERY_MIN   0x0037  /* u16, RW */
#define ATTR_RULE_MIN_GAP_MIN 0x0038  /* u16, RW */
#define ATTR_RULE_BUDGET_S    0x0039  /* u16, RW */
#define ATTR_RULE_COND_FLAGS  0x003A  /* u8,  RW: ZN_WP_COND_* bitmask */
#define ATTR_RULE_MOIST_BELOW 0x003B  /* u8,  RW: start below this soil % */
#define ATTR_RULE_MOIST_STOP  0x003C  /* u8,  RW: stop above this soil % (100 = no target) */
#define ATTR_RULE_PULSE_S     0x003D  /* u16, RW */
#define ATTR_RULE_SOAK_S      0x003E  /* u16, RW */
#define ATTR_RULE_MAX_PULSES  0x003F  /* u8,  RW */
#define ATTR_RULE_COMMIT      0x0040  /* u8,  W : 1=commit, 2=discard, 3=clear the slot   */
#define ATTR_RULE_VALID       0x0041  /* u8,  RO: 0 = ok, else the validator's reason     */
#define ATTR_RUN_RULE_NOW     0x0042  /* u8,  W : run rule i now (gates still apply); 0xFF = abort */

/* ---- Wi-Fi maintenance window (0x0050..) — ESP32-C6 only ----
 * On a board without Wi-Fi the attributes still exist so one Z2M converter serves both,
 * but the state reads 5 (disabled) and writing the window returns UNSUPPORTED. */
#define ATTR_WIFI_WINDOW      0x0050  /* u16, W : open the window for N minutes; 0 = close now */
#define ATTR_WIFI_STATE       0x0051  /* u8,  RO: zn_wifi_state_t                              */
#define ATTR_WIFI_IP4         0x0052  /* u32, RO: IPv4 address, 0 when not connected           */
#define ATTR_WIFI_LEFT_MIN    0x0053  /* u16, RO: minutes left before it closes itself         */

/* End Device only: how often we poll the parent, in SECONDS. Lets the rate be tuned against a
 * live network without reflashing; not persisted, so a reboot returns to the Kconfig value.
 * Ignored (UNSUPPORTED) on a Router build. */
#define ATTR_ZED_POLL_S       0x0054  /* u16, RW */

/* Web panel, controlled from Zigbee so a device you cannot browse to is still configurable.
 * Two knobs on purpose: one acts NOW, the other decides what happens at the next connect. */
#define ATTR_WEB_NOW          0x0055  /* u8, RW: 1 = start the server now, 0 = stop it now  */
#define ATTR_WEB_AUTOSTART    0x0056  /* u8, RW: start with Wi-Fi (persisted, default 1)    */

/* Link + duty monitoring, so Home Assistant can graph and alert on them rather than only
 * showing them on a page you have to open. */
#define ATTR_PING_MS          0x0057  /* u16, RO: last round trip to the ping target; 0 = no reply */
#define ATTR_PING_LOSS_PCT    0x0058  /* u8,  RO: packet loss since the link came up, percent      */
#define ATTR_TOTAL_RUN_S      0x0059  /* u32, RO: lifetime pump-seconds (persisted)                */
#define ATTR_ENERGY_WH        0x005A  /* u32, RO: runtime x rated power — an ESTIMATE, no sensor   */
#define ATTR_TIME_SOURCE      0x005B  /* u8,  RO: 0 none, 1 Zigbee coordinator, 2 SNTP            */
#define ATTR_TIME_AGE_S       0x005C  /* u32, RO: seconds since the last successful sync           */

/* Mirror the engine's live state into the read-only 0xFC00 diagnostics attributes. */
void zn_zigbee_report_engine(void);

/* What the device calls itself on the network, and which OTA images are meant for it. Filled
 * from zignode_config_t so a different product does not have to edit this component — and
 * more importantly does not accidentally answer to this project's Zigbee2MQTT converter or
 * accept this project's firmware images. NULL fields fall back to the built-in values. */
typedef struct {
    const char *manufacturer;
    const char *model;
    const char *sw_build_id;
    uint16_t    ota_manufacturer;
    uint16_t    ota_image_type;
    uint32_t    ota_file_version;
    uint32_t    channel_mask;
} zn_zb_identity_t;

/* Start the Zigbee task (creates endpoints, registers handlers, starts the stack).
 * `id` may be NULL, which means "use the component's own identity". */
esp_err_t zn_zigbee_device_start(const zn_zb_identity_t *id);

/* True once the device is actually ON a network (rejoined at boot or freshly steered), which
 * is what the OTA health gate waits for before confirming a new image. */
bool zn_zigbee_is_joined(void);

/* Live network identity for the diagnostics page. Any pointer may be NULL. Values are
 * meaningless until zn_zigbee_is_joined() returns true. */
void zn_zigbee_netinfo(uint16_t *pan_id, uint16_t *short_addr, uint8_t *channel,
                       uint32_t *poll_ms);   /* poll_ms = 0 on a Router build */

/* Link quality and coordinator round-trip, so the panel can answer "does HA still see us, and
 * how far away are we". parent_* is our uplink (the router/coordinator this device attaches to,
 * found in the neighbour table); recent_* is the signal of the last frame the radio heard;
 * rtt_* (ms) is measured on the ZCL Time read the device already issues periodically; and
 * coord_last_age_s is seconds since the coordinator last answered us (UINT32_MAX = never yet).
 * A small coord_last_age_s with a good parent LQI is the device-side proof it is still online
 * to Zigbee2MQTT/Home Assistant. */
typedef struct {
    bool     parent_found;
    uint16_t parent_short;
    uint8_t  parent_lqi;
    int8_t   parent_rssi;
    int8_t   recent_rssi;
    uint8_t  recent_lqi;
    uint16_t rtt_last_ms, rtt_min_ms, rtt_max_ms, rtt_avg_ms;
    uint32_t coord_replies;
    uint32_t coord_last_age_s;
} zn_zb_link_t;
void zn_zigbee_linkinfo(zn_zb_link_t *out);

/* Push attribute updates so HA/Z2M reflect device-initiated changes
 * (button press, auto-water, max-runtime cutoff, moisture reading). */
void zn_zigbee_report_pump(bool on, uint8_t flags);
void zn_zigbee_report_auto(bool enabled);
void zn_zigbee_report_moisture(int percent);

/* Leave the Zigbee network, erase zb_storage, and reboot (button long-press / reset). */
void zn_zigbee_factory_reset(void);
