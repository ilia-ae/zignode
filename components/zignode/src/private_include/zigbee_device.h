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

/* Air: Temperature 0x0402 + Relative Humidity 0x0405 + Pressure 0x0403 + CO2 0x040D.
 *
 * A SEPARATE endpoint, not more clusters on EP10/EP13, because ZCL gives one cluster instance per
 * endpoint and EP13's 0x0405 already means SOIL. Declaring air humidity as a second 0x0405 instance
 * here is precisely the mechanism the spec provides for two humidities on one device: EP13 keeps
 * its meaning, no coordinator-side entity moves, and the converter tells them apart by endpoint.
 *
 * 14, never 12: a coordinator that interviewed the v1 firmware still has the retired Mode endpoint
 * cached, and reusing the number would hand the air readings to whatever that cache says EP12 was.
 * Built only where CONFIG_ZIGNODE_ENABLE_ENVPRO meets BOARD_HAS_I2C, the pair envpro.c and the
 * registry already gate the driver on. The option alone is not enough: it arrives from
 * site.defaults, a per-MACHINE layer build_board.sh appends to EVERY board, so an H2 — which has no
 * I2C bus and therefore compiles the BME688 driver out entirely — would otherwise advertise four
 * measurement clusters that nothing on that build can ever write. An endpoint is interview-cached,
 * so an inert one pollutes the device page until someone re-pairs, unlike an attribute that can
 * read "not built". */
#define EP_CLIMATE     14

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
/* Character string, RO: the name the panel answers to, e.g. "zignode.local".
 *
 * The IP alone is not enough to reach this device and never was: it is a DHCP lease that moves, and
 * the panel only exists while the Wi-Fi window is open, so by the time somebody reads a stale
 * address it is often someone else's. The mDNS name is the stable half of that pair, and it is the
 * thing a person actually types. Reported rather than configured — it comes from
 * CONFIG_ZIGNODE_MDNS_HOST and changing it is a rebuild. */
#define ATTR_MDNS_HOST        0x005D

/* u8, RO: is the RTC's backup cell keeping time — 0 absent, 1 lost (VL set), 2 holding.
 *
 * Reported because the alternative is inferring it: a working cell shows up only as time_source
 * reading RTC after a cold start, and a dead one as the clock silently starting from nothing. The
 * chip answers the question directly via VL, so pass the answer on rather than make somebody
 * reconstruct it. */
#define ATTR_RTC_STATE        0x005E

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

/* ---- Air quality (0x0060..) — everything the ENV Pro produces that ZCL has no cluster for ----
 * The four MEASUREMENTS (T, RH, P, eCO2) are standard clusters on EP_CLIMATE; what lives here is
 * the derived half, plus the two questions the measurement clusters structurally cannot answer.
 *
 * Declared on EVERY board, the same choice as the Wi-Fi window block above: one Z2M converter then
 * serves the H2 and both C6 variants, and 0x0060 reading 0 is a cheaper way to say "no unit here"
 * than three converters are. 0x0069..0x006F are left free for a second climate unit or a PM sensor. */

/* u8, RO: 0 = no unit, 1 = present but still warming up, 2 = live. THREE states, not a boolean,
 * and not folded into the clusters' own sentinels: 0x0402 can say its MeasuredValue is invalid but
 * it cannot say WHY, and "nothing plugged in" versus "heater still settling" is the entire
 * diagnosis. The panel refuses to collapse those two; so does this. */
#define ATTR_CLIMATE_STATE    0x0060

/* u32, RO: raw MOX gas resistance in ohms, 0 when the heater has not reached its setpoint.
 * Zero is the sentinel rather than a second validity attribute because a heated film cannot
 * measure zero ohms, so the value is unambiguous on its own. This is the MEASUREMENT behind every
 * estimate below and the number that explains a drifting index. */
#define ATTR_GAS_OHM          0x0061
#define ATTR_IAQ_BASE_OHM     0x0062  /* u32, RO: tracked clean-air baseline — tells "the room got
                                       * worse" from "the baseline drifted", which the index alone
                                       * cannot                                                    */
#define ATTR_IAQ_INDEX        0x0063  /* u16, RO: 0..500, BSEC convention HIGHER = WORSE. No
                                       * standard cluster models an aggregate index; aq_pct is
                                       * deliberately absent, being 100-iaq/5 the converter derives */

/* u8, RO: 0..3, BSEC's accuracy scale. MANDATORY companion to 0x0063/0x0065 and to the eCO2 on
 * EP_CLIMATE: iaq.h's contract is that nobody presents a number the sensor has not earned, and a
 * bare 0x040D CO2 entity in Home Assistant has nowhere to carry that caveat. Never ship the
 * indices without it. */
#define ATTR_IAQ_ACCURACY     0x0064

/* u32, RO: breath-VOC equivalent in ppb. Custom because the pinned esp-zigbee-lib declares only
 * CO2 and PM2.5 from the concentration family — there is no VOC cluster to be standard on, and
 * routing it through Analog Input 0x000C would need converter code to say what the number means
 * anyway, which is strictly more machinery for the same entity. */
#define ATTR_BVOC_PPB         0x0065
#define ATTR_IAQ_WARMUP_S     0x0066  /* u16, RO: burn-in seconds left — turns "untrusted" into
                                       * "untrusted for another N seconds", i.e. wait vs debug     */

/* u16, RO each. TWO clocks on purpose, mirroring /api/status: the T/RH/P sample keeps refreshing
 * while a dead heater freezes the indices, so a single age would hide exactly the failure the
 * pair exists to expose. 0xFFFF = nothing to age yet. */
#define ATTR_IAQ_AGE_S        0x0067
#define ATTR_ENV_AGE_S        0x0068

/* ---- Voice unit (0x0070..) — read-only, because the unit is an INPUT ----
 * Declared on every board for the same reason as the block above; 0x0070 reads 0 where the unit
 * is not built in. */

/* u8, RO: 0 = not installed or the port never opened, 1 = listening, 2 = port open but silent.
 * A boolean would collapse "silent" into "absent", which is the one distinction both the OLED
 * page and the panel were built to preserve — with 0x0074 climbing, state 2 is the baud/framing
 * signature rather than dead hardware. */
#define ATTR_ASR_STATE        0x0070

/* u8, RO: id of the last recognised command; 0 = nothing heard yet. The ID, not the phrase: the
 * device owns the id and the label is a presentation concern, so the 42-word table stays in the
 * Z2M converter beside PUMP_MODE_LOOKUP instead of costing a ZCL char string per report. An
 * attribute report here is what makes a spoken word an automation trigger, which the panel cannot
 * offer at all. */
#define ATTR_ASR_LAST_ID      0x0071
#define ATTR_ASR_COUNT        0x0072  /* u32, RO: recognitions since boot                          */
#define ATTR_ASR_AGE_S        0x0073  /* u32, RO: seconds since that recognition                   */
#define ATTR_ASR_STRAY        0x0074  /* u32, RO: bytes discarded resynchronising. A climbing stray
                                       * with a static count is the baud/framing fault; without it
                                       * a remote observer only ever sees silence                  */

/* u16 / u8, RO. Both, because asr.h documents that "0 seconds left" means the window is SHUT and
 * also means no window is configured at all — 0x0076 is the only thing that tells them apart, and
 * they call for opposite actions. */
#define ATTR_ASR_WAKE_LEFT_S  0x0075
#define ATTR_ASR_WAKE_GATED   0x0076

/* ---- Node settings reachable only from here on a board with no Wi-Fi (0x0077..) ---- */

/* ZCL char string, RW: the POSIX TZ, applied through zn_time_set_tz() and persisted by it.
 * The STRING, not a numeric UTC offset: time_source.h refuses an offset because it cannot express
 * daylight saving, and a 06:00 watering rule would then slip an hour twice a year. This is the
 * highest-value gap on the H2, which has no Wi-Fi and therefore no panel at all — its zone is
 * otherwise frozen at CONFIG_ZIGNODE_TZ while the coordinator it takes its clock from may sit in
 * another country. Mind the inverted sign: Dubai (UTC+4) is "GST-4". */
#define ATTR_TZ               0x0077

/* u8, RW: 1 = u.FL connector, 0 = on-board ceramic; UNSUPPORTED on a board with no switch, the
 * same shape ATTR_ZED_POLL_S already uses on a Router build. Wi-Fi and 802.15.4 share the one
 * antenna, so this write can cut the link that sent it — which is exactly why the value is mirrored
 * back every tick: the read-back is what makes trying it safe. */
#define ATTR_ANTENNA_EXT      0x0078
#define ATTR_OLED_FLIP        0x0079  /* u8, RW: rotate the panel 180. Persisted in NVS already, so
                                       * this is genuinely "set it once, from wherever you are";
                                       * UNSUPPORTED where no display is built                     */
#define ATTR_OLED_AUTOPAGE    0x007A  /* u8, RW: display carousel on/off, same stub behaviour      */

/* u8, RW, acts ONLY on the magic value 0xA5; every other value is ignored. The magic matters: a
 * coordinator replaying cached attribute writes after a rejoin must not be able to restart the
 * node. Keeps the panel's refusal to reboot while the pump is running, for the same reason — the
 * relay's active-LOW line floats through a reset, so a restart mid-run can leave water flowing.
 * On the H2 this is the ONLY remote restart there is: no panel, no Wi-Fi, and a wedged node
 * otherwise needs someone to walk to it. */
#define ATTR_REBOOT           0x007B
#define ZB_REBOOT_MAGIC       0xA5    /* mirrored by REBOOT_MAGIC in the Z2M converter */

/* u8, RO: 0 = windowed or closed, 1 = held open, 2 = always-on by Kconfig. ATTR_WIFI_STATE 0x0051
 * reads 2 (connected) in all three cases and zn_wifi_remaining_min() returns 0 in all three by
 * design, so nothing else on the wire can tell "held" from "about to close itself".
 * The ACTION needs no attribute: ZN_WIFI_HOLD_OPEN is UINT16_MAX, so writing 65535 to
 * ATTR_WIFI_WINDOW already takes zn_wifi_open()'s hold branch. */
#define ATTR_WIFI_HELD        0x007C
#define ATTR_WIFI_RSSI        0x007D  /* s8, RO: dBm, 0 when not associated. The one Wi-Fi number
                                       * worth having BEFORE the window is opened — it answers
                                       * "will the OTA upload survive" without spending the window
                                       * to find out                                              */

/* ---- Two rule fields whose ids sit outside the 0x0030 block, which is full ----
 * Staged and committed exactly like every other rule field (write ATTR_RULE_SELECT first), and
 * republished by the same cursor; only the numbers are out of sequence. */

/* u8, RW: minutes after a missed time-of-day slot in which the rule still fires. Without it a rule
 * CREATED over Zigbee silently keeps whatever catch-up the slot happened to hold — zb_stage_load()
 * copies the stored rule whole, so the field survives a commit but can never be set. */
#define ATTR_RULE_TOD_CATCHUP 0x007E

/* u32, RW: (win_start_min << 16) | win_end_min, the packing idiom ATTR_IR_NEC and ATTR_EVTLOG_ENTRY
 * already use, so one id covers both halves of the window. ZN_WP_COND_TIME_WINDOW (0x003A bit1) was
 * settable while both halves stayed pinned at 0, and the engine reads start == end as "window
 * unused" — so the bit bought nothing but a clock requirement and the rule kept watering at 03:00
 * on a surface that claimed a window. Silent over-watering, not a veto. */
#define ATTR_RULE_TIME_WINDOW 0x007F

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
