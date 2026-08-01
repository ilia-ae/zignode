/*
 * zigbee_device.c — Zigbee stack, endpoints/clusters, action handler, reporting, OTA.
 * Classic esp_zb_* API (esp-zigbee-lib 1.6.x). Commissioning skeleton adapted from the
 * public-domain (CC0-1.0) Espressif esp-zigbee-sdk HA_on_off_light example; the
 * endpoint/cluster layout, dispatch and safety wiring are ours (clean-room).
 *
 * NOTE: this board has no local compiler in the authoring environment. Spots that are
 * version-sensitive in the esp_zb API are tagged `VERIFY` for the review pass / first
 * on-device build. The core control logic (pump_control.c) is independent of these.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "zigbee_device.h"
#include "app_config.h"
#include "pump_control.h"
#include "watering_engine.h"
#include "watering_program.h"
#include "moisture.h"
#include "nvs_store.h"
#include "status_led.h"
#include "ir_blaster.h"
#include "event_log.h"
#include "zn_module.h"

#include <string.h>
#include <inttypes.h>
#include "sdkconfig.h"
#include "zn_internal.h"
#include "esp_log.h"
#include "esp_check.h"
#include "nvs_flash.h"
#include "esp_system.h"     /* esp_restart() */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_zigbee_core.h"
#include "esp_zigbee_secur.h"          /* esp_zb_secur_network_min_join_lqi_set() */
#include "nwk/esp_zigbee_nwk.h"        /* esp_zb_nwk_get_next_neighbor() — parent link quality */
#include "esp_ieee802154.h"            /* esp_ieee802154_get_recent_rssi()/_lqi() */
#include "esp_timer.h"                 /* coordinator round-trip timing */
#include "aps/esp_zigbee_aps.h"        /* esp_zb_aps_get_trust_center_address() */
#include "zdo/esp_zigbee_zdo_command.h"/* esp_zb_zdo_device_bind_req() */
#include "zdo/esp_zigbee_zdo_common.h"
#include "zcl/esp_zigbee_zcl_time.h" /* ESP_ZB_ZDO_BIND_DST_ADDR_MODE_64_BIT_EXTENDED */
#include "ha/esp_zigbee_ha_standard.h"

#if CONFIG_ZIGNODE_ENABLE_OTA
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_timer.h"      /* stall watchdog for a download that stops mid-flight */
#endif

#include "wifi_window.h"    /* maintenance window; compiles to stubs without Wi-Fi */
#include "web_ui.h"
#include "time_source.h"

static const char *TAG = "zb";

/* ZCL character strings are length-prefixed, so the public API can take plain C strings and
 * we build the on-the-wire form here. Sized to the ZCL maximum plus the prefix and a NUL. */
static char s_manuf[34], s_model[34], s_swbuild[34];
static zn_zb_identity_t s_id;          /* resolved identity; zeroed = built-in defaults */

static void zcl_str(char *dst, size_t cap, const char *s, const char *builtin)
{
    if (!s) { memcpy(dst, builtin, strlen(builtin) + 1); return; }
    size_t n = strlen(s);
    if (n > cap - 2) n = cap - 2;
    dst[0] = (char)n;
    memcpy(dst + 1, s, n);
    dst[1 + n] = '\0';
}

/* Basic-cluster identity — MUST match the Z2M converter's zigbeeModel/vendor.
 * modelId is per-board so Z2M can tell the M5NanoH2 and the XIAO-C6 variants apart. */
#define ZB_MANUF_NAME  "\x07" "ilia-ae"              /* len 7  */
#if   defined(CONFIG_ZIGNODE_BOARD_XIAO_C6_EXP)
#define ZB_MODEL_NAME  "\x0D" "ZigNode.C6Exp"       /* len 13 (XIAO C6 + Expansion Base) */
#elif defined(CONFIG_ZIGNODE_BOARD_XIAO_C6)
#define ZB_MODEL_NAME  "\x0A" "ZigNode.C6"          /* len 10 (Seeed XIAO ESP32-C6)      */
#else /* M5NanoH2 (or CUSTOM) */
#define ZB_MODEL_NAME  "\x0A" "ZigNode.H2"    /* len 10 (M5Stack NanoH2)           */
#endif
/* swBuildId (Basic 0x4000) = Home Assistant / Z2M "Firmware version". ZCL char string:
 * first byte is the length. Bump this on each release. */
#define ZB_SW_BUILD_ID "\x05" "2.0.0"                 /* len 5  */

#define HA_ON_OFF_OUTPUT_DEVICE_ID  ESP_ZB_HA_ON_OFF_OUTPUT_DEVICE_ID
#define HUMIDITY_SENSOR_DEVICE_ID   0x0307            /* generic sensor device id (Z2M binds by cluster) */

/* Soil Moisture Measurement. esp-zigbee-lib models Relative Humidity but not this one, so we
 * declare it ourselves — as a CLIENT, because we do not measure soil, we LISTEN to something
 * that does. EFEKTA and most DIY soil sensors report on it. */
#define ZN_ZCL_CLUSTER_ID_SOIL_MOISTURE  0x0408
#define ZN_ZCL_ATTR_SOIL_MEASURED_VALUE  0x0000

#ifndef ESP_ZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT
#define ESP_ZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT 0x0405
#endif

/* ---------------------------------------------------------------------------
 * Per-application config macros. In the Espressif esp-zigbee-sdk examples these
 * are defined locally in each example's header (they encode app choices: role,
 * max children, ED timeouts, channel mask) and are NOT shipped by the library.
 * Guarded with #ifndef so a future lib that does provide them still wins.
 * VERIFY the RADIO/HOST field names against the pinned esp-zigbee-lib on first build.
 * ------------------------------------------------------------------------- */
#ifndef INSTALLCODE_POLICY_ENABLE
#define INSTALLCODE_POLICY_ENABLE  false
#endif
#ifndef ED_AGING_TIMEOUT
#define ED_AGING_TIMEOUT  ESP_ZB_ED_AGING_TIMEOUT_64MIN
#endif
#ifndef ED_KEEP_ALIVE
#define ED_KEEP_ALIVE  3000       /* ms */
#endif
#ifndef MAX_CHILDREN
#define MAX_CHILDREN  10
#endif
#if defined(CONFIG_ZB_ZED)
/* Configured parent-poll interval. A debug build polls far more often so join and delivery
 * problems are visible in seconds instead of a minute. */
static inline uint32_t poll_interval_ms(void)
{
#if CONFIG_ZB_DEBUG_MODE
    return CONFIG_ZIGNODE_ZED_POLL_DEBUG_MS;
#else
    return CONFIG_ZIGNODE_ZED_POLL_MS;
#endif
}
#endif

#ifndef ESP_ZB_ZR_CONFIG
#define ESP_ZB_ZR_CONFIG()                                    \
    {                                                         \
        .esp_zb_role = ESP_ZB_DEVICE_TYPE_ROUTER,             \
        .install_code_policy = INSTALLCODE_POLICY_ENABLE,     \
        .nwk_cfg.zczr_cfg = { .max_children = MAX_CHILDREN }, \
    }
#endif
#ifndef ESP_ZB_ZED_CONFIG
#define ESP_ZB_ZED_CONFIG()                                   \
    {                                                         \
        .esp_zb_role = ESP_ZB_DEVICE_TYPE_ED,                 \
        .install_code_policy = INSTALLCODE_POLICY_ENABLE,     \
        .nwk_cfg.zed_cfg = {                                  \
            .ed_timeout = ED_AGING_TIMEOUT,                   \
            .keep_alive = ED_KEEP_ALIVE,                      \
        },                                                    \
    }
#endif
#ifndef ESP_ZB_DEFAULT_RADIO_CONFIG
#define ESP_ZB_DEFAULT_RADIO_CONFIG()  { .radio_mode = ZB_RADIO_MODE_NATIVE }
#endif
#ifndef ESP_ZB_DEFAULT_HOST_CONFIG
#define ESP_ZB_DEFAULT_HOST_CONFIG()   { .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE }
#endif
#ifndef ESP_ZB_PRIMARY_CHANNEL_MASK
#define ESP_ZB_PRIMARY_CHANNEL_MASK  ESP_ZB_TRANSCEIVER_ALL_CHANNELS_MASK
#endif

/* Optionally pin network steering to ONE channel (CONFIG_ZIGNODE_ZB_PRIMARY_CHANNEL = 11..26).
 * ESP32-H2 all-channel scanning is unreliable when joining a busy network; pinning to the
 * coordinator's channel makes the join fast + deterministic. 0 (default) = scan all. */
#if defined(CONFIG_ZIGNODE_ZB_PRIMARY_CHANNEL) && (CONFIG_ZIGNODE_ZB_PRIMARY_CHANNEL >= 11) && (CONFIG_ZIGNODE_ZB_PRIMARY_CHANNEL <= 26)
#define PUMP_CHANNEL_MASK  (1UL << (CONFIG_ZIGNODE_ZB_PRIMARY_CHANNEL))
#else
#define PUMP_CHANNEL_MASK  ESP_ZB_PRIMARY_CHANNEL_MASK
#endif

/* Minimum parent LQI accepted when joining. The ZBOSS default (32) makes an ESP32-H2
 * silently reject the coordinator's beacon and loop forever on "steering failed
 * (ESP_FAIL)" without ever emitting an association request — so the coordinator sees
 * nothing. 0 = accept the best parent heard regardless of link quality. See Kconfig
 * PUMP_ZB_MIN_JOIN_LQI and esp-zigbee-sdk #363. */
#ifndef CONFIG_ZIGNODE_ZB_MIN_JOIN_LQI
#define CONFIG_ZIGNODE_ZB_MIN_JOIN_LQI  0
#endif

static bool s_stack_started = false;

/* Coordinator round-trip, measured on the periodic ZCL Time read. Timestamps are ms-since-boot
 * kept in uint32_t ON PURPOSE: they are written by the Zigbee/timer task and read from the HTTP
 * task, and a 32-bit load/store is atomic on this core while a 64-bit one would tear. All
 * arithmetic is unsigned so the ~49-day ms wrap is harmless. s_coord_req_ms is the outstanding
 * read (0 = none pending); the reply timestamps it and marks that the coordinator just spoke to
 * us. Occasional overlap (a reply landing after a newer request) only shortens one sample. */
static volatile uint32_t s_coord_req_ms;
static volatile uint32_t s_coord_resp_ms;
static volatile uint16_t s_coord_rtt_last;
static volatile uint16_t s_coord_rtt_min = 0xFFFF;
static volatile uint16_t s_coord_rtt_max;
static volatile uint32_t s_coord_rtt_sum;
static volatile uint32_t s_coord_replies;

#if CONFIG_ZB_DEBUG_MODE
/* Runtime ZBOSS trace router (only present in the debug stack lib). Level 4, subsystems
 * MAC|NWK|ZDO (0x4C) — enough to see beacon/scan results and the ZDO commissioning
 * "Can't find PAN to join to!" line that explains a steering ESP_FAIL. */
extern void zb_esp_trace_config(uint32_t trace_level, uint32_t trace_mask);
#endif

/* ---------------------------------------------------------------------------
 * Endpoint / cluster construction
 * ------------------------------------------------------------------------- */

#if CONFIG_ZIGNODE_ENABLE_ZB_CONFIG_CLUSTER
/* Custom config cluster 0xFC00 (plain custom cluster, no manufacturer framing). */
static esp_zb_attribute_list_t *create_cfg_cluster(void)
{
    esp_zb_attribute_list_t *cl = esp_zb_zcl_attr_list_create(PUMP_CFG_CLUSTER_ID);

    uint16_t u16;
    uint32_t u32;
    uint8_t  u8;
    const uint8_t RW = ESP_ZB_ZCL_ATTR_ACCESS_READ_WRITE;
    const uint8_t RO = ESP_ZB_ZCL_ATTR_ACCESS_READ_ONLY;

    u16 = zn_settings()->max_runtime_s;  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MAX_RUNTIME_S,   ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u16 = zn_settings()->min_off_time_s; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MIN_OFF_TIME_S,  ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u8  = zn_settings()->dry_threshold_pct; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_DRY_THRESHOLD, ESP_ZB_ZCL_ATTR_TYPE_U8, RW, &u8);
    u8  = zn_settings()->wet_threshold_pct; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WET_THRESHOLD, ESP_ZB_ZCL_ATTR_TYPE_U8, RW, &u8);
    u32 = zn_settings()->auto_interval_s; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_AUTO_INTERVAL_S, ESP_ZB_ZCL_ATTR_TYPE_U32, RW, &u32);
    u16 = zn_settings()->auto_duration_s; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_AUTO_DURATION_S, ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u16 = zn_settings()->moist_raw_air;   esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MOIST_RAW_AIR,   ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u16 = zn_settings()->moist_raw_water; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MOIST_RAW_WATER, ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u8  = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_STATUS_FLAGS,     ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
    u8  = (uint8_t)zn_settings()->mode;   esp_zb_custom_cluster_add_custom_attr(cl, ATTR_PUMP_MODE,        ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_IR_NEC,           ESP_ZB_ZCL_ATTR_TYPE_U32, RW, &u32);
    u16 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_PUMP_PULSE_S,     ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    /* ---- watering engine + programmable rules ---- */
    {
        zn_wp_program_t pr; zn_wp_get(&pr);
        u8  = 0xFF; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_EXT_MOISTURE,    ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = 0xFF; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MOIST_AGE_MIN,   ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
        u8  = 0xFF; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MOIST_EFFECTIVE, ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
        u8  = 0;    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MOIST_SOURCE,    ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
        u8  = 0;    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_ENGINE_STATE,    ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
        u8  = 0;    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_ENGINE_VETO,     ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
        u16 = 0;    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_TODAY_RUN_S,     ESP_ZB_ZCL_ATTR_TYPE_U16, RO, &u16);
        u8  = 0;    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_TODAY_RUNS,      ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);

        u16 = pr.daily_budget_s;     esp_zb_custom_cluster_add_custom_attr(cl, ATTR_DAILY_BUDGET_S, ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u8  = pr.daily_max_runs;     esp_zb_custom_cluster_add_custom_attr(cl, ATTR_DAILY_MAX_RUNS, ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u16 = pr.global_min_gap_min; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_GLOBAL_MIN_GAP, ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u16 = pr.moist_max_age_min;  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_MOIST_MAX_AGE,  ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u8  = pr.active_profile;     esp_zb_custom_cluster_add_custom_attr(cl, ATTR_ACTIVE_PROFILE, ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = pr.flags;              esp_zb_custom_cluster_add_custom_attr(cl, ATTR_PROGRAM_FLAGS,  ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u16 = pr.boot_grace_s;       esp_zb_custom_cluster_add_custom_attr(cl, ATTR_BOOT_GRACE_S,   ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u32 = 0;                     esp_zb_custom_cluster_add_custom_attr(cl, ATTR_PROGRAM_SERIAL, ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);

        /* rule editor: staging fields, seeded from rule 0 */
        const zn_wp_rule_t *r0 = &pr.rule[0];
        u8  = 0;                  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_SELECT,      ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = r0->enabled;        esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_ENABLED,     ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = r0->trigger;        esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_TRIGGER,     ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = r0->action;         esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_ACTION,      ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = r0->profile_mask;   esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_PROFILES,    ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u16 = r0->tod_min;        esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_TOD_MIN,     ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u8  = r0->dow_mask;       esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_DOW_MASK,    ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u16 = r0->every_min;      esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_EVERY_MIN,   ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u16 = r0->min_gap_min;    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_MIN_GAP_MIN, ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u16 = r0->budget_s;       esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_BUDGET_S,    ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u8  = r0->cond_flags;     esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_COND_FLAGS,  ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = r0->moist_below_pct;esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_MOIST_BELOW, ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = r0->moist_stop_pct; esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_MOIST_STOP,  ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u16 = r0->pulse_s;        esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_PULSE_S,     ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u16 = r0->soak_s;         esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_SOAK_S,      ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
        u8  = r0->max_pulses;     esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_MAX_PULSES,  ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = 0;                  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_COMMIT,      ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
        u8  = 0;                  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RULE_VALID,       ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
        u8  = 0xFF;               esp_zb_custom_cluster_add_custom_attr(cl, ATTR_RUN_RULE_NOW,     ESP_ZB_ZCL_ATTR_TYPE_U8,  RW, &u8);
    }

    /* Wi-Fi maintenance window. Declared on BOTH boards so one converter serves both: on the
     * H2 the state simply reads ZN_WIFI_DISABLED and a write is rejected. */
    u16 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WIFI_WINDOW,   ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u8  = (uint8_t)zn_wifi_state();   esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WIFI_STATE,    ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WIFI_IP4,      ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);
    u16 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WIFI_LEFT_MIN, ESP_ZB_ZCL_ATTR_TYPE_U16, RO, &u16);
#if defined(CONFIG_ZB_ZED)
    u16 = (uint16_t)(poll_interval_ms() / 1000);
#else
    u16 = 0;                          /* Router: polling does not apply */
#endif
    esp_zb_custom_cluster_add_custom_attr(cl, ATTR_ZED_POLL_S, ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u8 = zn_web_running()   ? 1 : 0;  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WEB_NOW,       ESP_ZB_ZCL_ATTR_TYPE_U8, RW, &u8);
    u8 = zn_web_autostart() ? 1 : 0;  esp_zb_custom_cluster_add_custom_attr(cl, ATTR_WEB_AUTOSTART, ESP_ZB_ZCL_ATTR_TYPE_U8, RW, &u8);
    u16 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_PING_MS,       ESP_ZB_ZCL_ATTR_TYPE_U16, RO, &u16);
    u8  = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_PING_LOSS_PCT, ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_TOTAL_RUN_S,   ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_ENERGY_WH,     ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);
    u8  = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_TIME_SOURCE,   ESP_ZB_ZCL_ATTR_TYPE_U8,  RO, &u8);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_TIME_AGE_S,    ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);

#if CONFIG_ZIGNODE_ENABLE_EVENTLOG
    u16 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_EVTLOG_COUNT,     ESP_ZB_ZCL_ATTR_TYPE_U16, RO, &u16);
    u16 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_EVTLOG_SELECT,    ESP_ZB_ZCL_ATTR_TYPE_U16, RW, &u16);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_EVTLOG_ENTRY,     ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);
    u32 = 0;                          esp_zb_custom_cluster_add_custom_attr(cl, ATTR_EVTLOG_TIME,      ESP_ZB_ZCL_ATTR_TYPE_U32, RO, &u32);
#endif

    return cl;
}
#endif /* CONFIG_ZIGNODE_ENABLE_ZB_CONFIG_CLUSTER */

#if CONFIG_ZIGNODE_ENABLE_OTA
/* OTA Upgrade client cluster (see esp_zigbee_ota/ota_client). VERIFY struct/field names. */
#define OTA_UPGRADE_MANUFACTURER  0x131B
/* Per-board (Kconfig): the H2 and the C6 must never share an image type, or a coordinator
 * would happily hand one board the other's image. */
#define OTA_UPGRADE_IMAGE_TYPE    CONFIG_ZIGNODE_OTA_IMAGE_TYPE
/* Bumped per release via Kconfig: a coordinator only offers an image whose fileVersion is
 * higher than the one the device reports, so a hard-coded constant means "never update". */
#define OTA_UPGRADE_FILE_VERSION  CONFIG_ZIGNODE_OTA_FILE_VERSION
#define OTA_UPGRADE_HW_VERSION    0x0101
#define OTA_UPGRADE_MAX_DATA_SIZE 223

static esp_zb_attribute_list_t *create_ota_cluster(void)
{
    esp_zb_ota_cluster_cfg_t ota_cfg = {
        .ota_upgrade_file_version        = s_id.ota_file_version,
        .ota_upgrade_downloaded_file_ver = 0xFFFFFFFF,
        .ota_upgrade_manufacturer        = s_id.ota_manufacturer,
        .ota_upgrade_image_type          = s_id.ota_image_type,
    };
    esp_zb_attribute_list_t *ota = esp_zb_ota_cluster_create(&ota_cfg);

    esp_zb_zcl_ota_upgrade_client_variable_t var = {
        /* Minutes. NOT the ZCL default of 24 h: after a NO_IMAGE_AVAILABLE reply the client
         * ignores further Image Notify commands until this interval elapses, and Z2M's
         * "check for update" always answers NO_IMAGE_AVAILABLE — so the default would let one
         * check silence the device for a day. See CONFIG_ZIGNODE_OTA_QUERY_INTERVAL_MIN. */
        .timer_query   = CONFIG_ZIGNODE_OTA_QUERY_INTERVAL_MIN,
        .hw_version    = OTA_UPGRADE_HW_VERSION,
        .max_data_size = OTA_UPGRADE_MAX_DATA_SIZE,
    };
    esp_zb_ota_cluster_add_attr(ota, ESP_ZB_ZCL_ATTR_OTA_UPGRADE_CLIENT_DATA_ID, &var);
    return ota;
}
#endif /* CONFIG_ZIGNODE_ENABLE_OTA */

/* EP10 — Pump: Basic(+identity) + Identify + On/Off + custom 0xFC00 + OTA client. */
static esp_zb_cluster_list_t *create_pump_ep(void)
{
    esp_zb_on_off_light_cfg_t cfg = ESP_ZB_DEFAULT_ON_OFF_LIGHT_CONFIG();
    esp_zb_cluster_list_t *cl = esp_zb_on_off_light_clusters_create(&cfg);

    /* stamp manufacturer + model onto the Basic cluster so Z2M identifies us */
    esp_zb_cluster_list_t *iter = cl; (void)iter;
    esp_zb_attribute_list_t *basic = esp_zb_cluster_list_get_cluster(
        cl, ESP_ZB_ZCL_CLUSTER_ID_BASIC, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    if (basic) {
        esp_zb_basic_cluster_add_attr(basic, ESP_ZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, s_manuf);
        esp_zb_basic_cluster_add_attr(basic, ESP_ZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, s_model);
        /* swBuildId -> Z2M/HA "Firmware version" (was "Unknown" without it). */
        esp_zb_basic_cluster_add_attr(basic, ESP_ZB_ZCL_ATTR_BASIC_SW_BUILD_ID, s_swbuild);
    }

#if CONFIG_ZIGNODE_ENABLE_ZB_CONFIG_CLUSTER
    esp_zb_cluster_list_add_custom_cluster(cl, create_cfg_cluster(), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
#endif
#if CONFIG_ZIGNODE_ENABLE_OTA
    esp_zb_cluster_list_add_ota_cluster(cl, create_ota_cluster(), ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE);
#endif
    return cl;
}

/* EP11/EP12 — a bare On/Off Output endpoint (Identify + On/Off only; Basic lives on EP10). */
static esp_zb_cluster_list_t *create_onoff_ep(void)
{
    esp_zb_cluster_list_t *cl = esp_zb_zcl_cluster_list_create();

    esp_zb_identify_cluster_cfg_t id_cfg = { .identify_time = 0 };
    esp_zb_cluster_list_add_identify_cluster(cl, esp_zb_identify_cluster_create(&id_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_on_off_cluster_cfg_t onoff_cfg = { .on_off = false };
    esp_zb_cluster_list_add_on_off_cluster(cl, esp_zb_on_off_cluster_create(&onoff_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    return cl;
}

/* EP13 — Soil: Basic(min) + Identify + Relative Humidity Measurement (soil % as humidity). */
static esp_zb_cluster_list_t *create_soil_ep(void)
{
    esp_zb_cluster_list_t *cl = esp_zb_zcl_cluster_list_create();

    esp_zb_basic_cluster_cfg_t basic_cfg = {
        .zcl_version = ESP_ZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = 0x01,   /* mains */
    };
    esp_zb_cluster_list_add_basic_cluster(cl, esp_zb_basic_cluster_create(&basic_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_identify_cluster_cfg_t id_cfg = { .identify_time = 0 };
    esp_zb_cluster_list_add_identify_cluster(cl, esp_zb_identify_cluster_create(&id_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    /* Relative Humidity Measurement 0x0405 (measured value in centi-%RH: 0..10000). */
    esp_zb_humidity_meas_cluster_cfg_t hum_cfg = {
        .measured_value = 0,
        .min_value = 0,
        .max_value = 10000,
    };
    esp_zb_cluster_list_add_humidity_meas_cluster(cl, esp_zb_humidity_meas_cluster_create(&hum_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    /* Soil Moisture 0x0408 as a CLIENT. This is what makes the pump autonomous: a coordinator
     * can bind a battery soil sensor straight to this endpoint, and its reports then arrive
     * here directly — the plant gets watered on real moisture with Home Assistant switched
     * off, instead of depending on HA to relay readings into 0xFC00.
     *
     * A client cluster has no attributes of its own; declaring it is what makes the endpoint
     * a legal bind target and what makes the stack deliver the reports to us. */
    uint16_t soil_dummy = 0;
    esp_zb_attribute_list_t *soil = esp_zb_zcl_attr_list_create(ZN_ZCL_CLUSTER_ID_SOIL_MOISTURE);
    esp_zb_custom_cluster_add_custom_attr(soil, ZN_ZCL_ATTR_SOIL_MEASURED_VALUE,
                                          ESP_ZB_ZCL_ATTR_TYPE_U16,
                                          ESP_ZB_ZCL_ATTR_ACCESS_READ_ONLY, &soil_dummy);
    esp_zb_cluster_list_add_custom_cluster(cl, soil, ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE);
    return cl;
}

static esp_zb_ep_list_t *build_endpoints(void)
{
    esp_zb_ep_list_t *ep_list = esp_zb_ep_list_create();

    esp_zb_endpoint_config_t ep_pump = {
        .endpoint = EP_PUMP, .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = HA_ON_OFF_OUTPUT_DEVICE_ID, .app_device_version = 0,
    };
    esp_zb_ep_list_add_ep(ep_list, create_pump_ep(), ep_pump);

    esp_zb_endpoint_config_t ep_auto = {
        .endpoint = EP_AUTOWATER, .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = HA_ON_OFF_OUTPUT_DEVICE_ID, .app_device_version = 0,
    };
    esp_zb_ep_list_add_ep(ep_list, create_onoff_ep(), ep_auto);

    esp_zb_endpoint_config_t ep_soil = {
        .endpoint = EP_SOIL, .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = HUMIDITY_SENSOR_DEVICE_ID, .app_device_version = 0,
    };
    esp_zb_ep_list_add_ep(ep_list, create_soil_ep(), ep_soil);

    return ep_list;
}

/* ---------------------------------------------------------------------------
 * Attribute reporting (periodic) for On/Off (EP10) and Humidity (EP13)
 * ------------------------------------------------------------------------- */
/* Create a binding on THIS device (src EP/cluster -> coordinator) so autonomous attribute
 * reports always have a destination. The coordinator normally sets this up via Configure
 * Reporting, but that binding does NOT survive a device power-cycle — so reporting silently
 * stopped after a reboot until a manual Z2M "Reconfigure". Doing it ourselves on every boot
 * (configure_reporting runs on both first-join and rejoin) makes reporting power-cycle-proof.
 * req_dst_addr = our own short address -> the binding entry is stored locally. Identical
 * duplicate bindings are coalesced by the stack, so re-running each boot is safe. */
static void selfbind_cb(esp_zb_zdp_status_t status, void *ctx)
{
    ESP_LOGI(TAG, "self-bind EP%d -> coordinator: status %d", (int)(intptr_t)ctx, (int)status);
}

static void selfbind_to_coordinator(uint8_t src_ep, uint16_t cluster_id)
{
    esp_zb_zdo_bind_req_param_t req = {0};
    esp_zb_get_long_address(req.src_address);                         /* our IEEE (holds the entry) */
    req.src_endp      = src_ep;
    req.cluster_id    = cluster_id;
    req.dst_addr_mode = ESP_ZB_ZDO_BIND_DST_ADDR_MODE_64_BIT_EXTENDED;
    esp_zb_aps_get_trust_center_address(req.dst_address_u.addr_long); /* trust center == coordinator */
    req.dst_endp      = 1;                                            /* coordinator app endpoint */
    req.req_dst_addr  = esp_zb_get_short_address();                   /* self -> store binding locally */
    esp_zb_zdo_device_bind_req(&req, selfbind_cb, (void *)(intptr_t)src_ep);
}

static void configure_reporting(void)
{
    /* Bind our reportable clusters to the coordinator first, so the reports below have
     * somewhere to go even after a power-cycle (see selfbind_to_coordinator). */
    selfbind_to_coordinator(EP_PUMP,      ESP_ZB_ZCL_CLUSTER_ID_ON_OFF);
    selfbind_to_coordinator(EP_AUTOWATER, ESP_ZB_ZCL_CLUSTER_ID_ON_OFF);
    selfbind_to_coordinator(EP_SOIL,      ESP_ZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT);

    esp_zb_zcl_reporting_info_t rep_onoff = {
        .direction    = ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI,
        .ep           = EP_PUMP,
        .cluster_id   = ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
        .cluster_role = ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        .attr_id      = ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
        .dst.profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .manuf_code   = ESP_ZB_ZCL_ATTR_NON_MANUFACTURER_SPECIFIC,
        .u.send_info  = {
            .min_interval = REPORT_MIN_INTERVAL_S, .max_interval = REPORT_MAX_INTERVAL_S,
            .def_min_interval = REPORT_MIN_INTERVAL_S, .def_max_interval = REPORT_MAX_INTERVAL_S,
            .delta.u8 = 1,
        },
    };
    esp_zb_zcl_update_reporting_info(&rep_onoff);

    /* Auto-water On/Off (EP11) — same heartbeat + on-change so its state survives a
     * power-cycle without depending on the coordinator re-configuring reporting. */
    esp_zb_zcl_reporting_info_t rep_auto = {
        .direction    = ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI,
        .ep           = EP_AUTOWATER,
        .cluster_id   = ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
        .cluster_role = ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        .attr_id      = ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
        .dst.profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .manuf_code   = ESP_ZB_ZCL_ATTR_NON_MANUFACTURER_SPECIFIC,
        .u.send_info  = {
            .min_interval = REPORT_MIN_INTERVAL_S, .max_interval = REPORT_MAX_INTERVAL_S,
            .def_min_interval = REPORT_MIN_INTERVAL_S, .def_max_interval = REPORT_MAX_INTERVAL_S,
            .delta.u8 = 1,
        },
    };
    esp_zb_zcl_update_reporting_info(&rep_auto);

    esp_zb_zcl_reporting_info_t rep_hum = {
        .direction    = ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI,
        .ep           = EP_SOIL,
        .cluster_id   = ESP_ZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT,
        .cluster_role = ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        .attr_id      = 0x0000,   /* MeasuredValue */
        .dst.profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .manuf_code   = ESP_ZB_ZCL_ATTR_NON_MANUFACTURER_SPECIFIC,
        .u.send_info  = {
            .min_interval = REPORT_MIN_INTERVAL_S, .max_interval = REPORT_MAX_INTERVAL_S,
            .def_min_interval = REPORT_MIN_INTERVAL_S, .def_max_interval = REPORT_MAX_INTERVAL_S,
            .delta.u16 = 100,   /* report on >=1 %RH change */
        },
    };
    esp_zb_zcl_update_reporting_info(&rep_hum);
}

/* ---------------------------------------------------------------------------
 * Incoming attribute writes (On/Off commands + custom config)
 * ------------------------------------------------------------------------- */
/* ================= rule editor: staging + commit =================================
 * Field writes land in this RAM copy, never in the live program: a 20-attribute edit
 * must not let the engine act on a half-written rule. rule_commit applies it. */
static zn_wp_rule_t s_stage;
static uint8_t      s_stage_idx;

/* Push the staging copy out to the cursor attributes so a reader sees what it edits. */
static void zb_stage_publish(void)
{
    const uint8_t role = ESP_ZB_ZCL_CLUSTER_SERVER_ROLE;
    uint8_t  u8;  uint16_t u16;
#define SETA(id, var) esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, (id), &(var), false)
    u8 = s_stage_idx;            SETA(ATTR_RULE_SELECT, u8);
    u8 = s_stage.enabled;        SETA(ATTR_RULE_ENABLED, u8);
    u8 = s_stage.trigger;        SETA(ATTR_RULE_TRIGGER, u8);
    u8 = s_stage.action;         SETA(ATTR_RULE_ACTION, u8);
    u8 = s_stage.profile_mask;   SETA(ATTR_RULE_PROFILES, u8);
    u16 = s_stage.tod_min;       SETA(ATTR_RULE_TOD_MIN, u16);
    u8 = s_stage.dow_mask;       SETA(ATTR_RULE_DOW_MASK, u8);
    u16 = s_stage.every_min;     SETA(ATTR_RULE_EVERY_MIN, u16);
    u16 = s_stage.min_gap_min;   SETA(ATTR_RULE_MIN_GAP_MIN, u16);
    u16 = s_stage.budget_s;      SETA(ATTR_RULE_BUDGET_S, u16);
    u8 = s_stage.cond_flags;     SETA(ATTR_RULE_COND_FLAGS, u8);
    u8 = s_stage.moist_below_pct;SETA(ATTR_RULE_MOIST_BELOW, u8);
    u8 = s_stage.moist_stop_pct; SETA(ATTR_RULE_MOIST_STOP, u8);
    u16 = s_stage.pulse_s;       SETA(ATTR_RULE_PULSE_S, u16);
    u16 = s_stage.soak_s;        SETA(ATTR_RULE_SOAK_S, u16);
    u8 = s_stage.max_pulses;     SETA(ATTR_RULE_MAX_PULSES, u8);
    u8 = (uint8_t)zn_wp_validate_rule(&s_stage);  SETA(ATTR_RULE_VALID, u8);
#undef SETA
}

/* Mirror the program serial immediately after an accepted write. The tick refreshes it too, but
 * five seconds later — and program_serial is exactly the attribute a HA script polls to confirm
 * "my edit landed". Sets the attribute directly on purpose: the action handler already runs in
 * the Zigbee stack task, so zn_zigbee_report_engine()'s esp_zb_lock_acquire() would self-block. */
static void zb_publish_serial(void)
{
    uint32_t s = zn_wp_serial();
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                                 ATTR_PROGRAM_SERIAL, &s, false);
}

static void zb_stage_load(uint8_t idx)
{
    if (idx >= ZN_WP_MAX_RULES) idx = 0;
    s_stage_idx = idx;
    if (zn_wp_rule_get(idx, &s_stage) != ESP_OK) memset(&s_stage, 0, sizeof(s_stage));
    zb_stage_publish();
}

/* Mirror engine + program state into the read-only attributes (called from the tick's
 * report path and after any program write). */
void zn_zigbee_report_engine(void)
{
    if (!s_stack_started) return;
    const uint8_t role = ESP_ZB_ZCL_CLUSTER_SERVER_ROLE;
    uint8_t age = 0xFF; zn_msrc_t src = ZN_MSRC_LOCAL_ADC;
    int eff = zn_we_effective_moisture(&age, &src);
    uint8_t u8; uint16_t u16; uint32_t u32;
    esp_zb_lock_acquire(portMAX_DELAY);
    u8 = (eff < 0) ? 0xFF : (uint8_t)eff;
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_MOIST_EFFECTIVE, &u8, false);
    u8 = age;   esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_MOIST_AGE_MIN, &u8, false);
    u8 = (uint8_t)src; esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_MOIST_SOURCE, &u8, false);
    u8 = (uint8_t)zn_we_state();     esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_ENGINE_STATE, &u8, false);
    u8 = (uint8_t)zn_we_last_veto(); esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_ENGINE_VETO, &u8, false);
    u16 = zn_we_today_run_s();       esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_TODAY_RUN_S, &u16, false);
    u8 = zn_we_today_runs();         esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_TODAY_RUNS, &u8, false);
    u32 = zn_wp_serial();            esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_PROGRAM_SERIAL, &u32, false);
    u8  = (uint8_t)zn_wifi_state();  esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_WIFI_STATE,    &u8,  false);
    u32 = zn_wifi_ip4();             esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_WIFI_IP4,      &u32, false);
    u16 = zn_wifi_remaining_min();   esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_WIFI_LEFT_MIN, &u16, false);
    u8  = zn_web_running() ? 1 : 0;  esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_WEB_NOW,      &u8,  false);

    uint32_t prtt = 0, psent = 0, plost = 0;
    zn_wifi_ping_stats(&prtt, &psent, &plost, NULL, 0);
    u16 = (uint16_t)(prtt > 65535 ? 65535 : prtt);
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_PING_MS, &u16, false);
    u8 = psent ? (uint8_t)((plost * 100u) / psent) : 0;
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_PING_LOSS_PCT, &u8, false);

    const uint32_t run_s = zn_pump_total_run_s();
    u32 = run_s;
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_TOTAL_RUN_S, &u32, false);
    /* Wh = seconds x milliwatts / 3.6e6. Integer maths on purpose: a fractional watt-hour
     * from a nameplate estimate would be false precision. */
    u32 = (uint32_t)(((uint64_t)run_s * CONFIG_ZIGNODE_POWER_MW) / 3600000ULL);
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_ENERGY_WH, &u32, false);

    u8  = (uint8_t)zn_time_source();
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_TIME_SOURCE, &u8, false);
    {   /* UINT32_MAX means "never synced"; clamp so a dashboard shows a number, not 4 billion */
        uint32_t age = zn_time_age_s();
        u32 = (age == UINT32_MAX) ? 0xFFFFFFFEu : age;
    }
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, role, ATTR_TIME_AGE_S, &u32, false);
    esp_zb_lock_release();
}

static esp_err_t on_set_attr(const esp_zb_zcl_set_attr_value_message_t *msg)
{
    ESP_RETURN_ON_FALSE(msg, ESP_FAIL, TAG, "empty set-attr msg");
    ESP_RETURN_ON_FALSE(msg->info.status == ESP_ZB_ZCL_STATUS_SUCCESS, ESP_ERR_INVALID_ARG, TAG,
                        "set-attr bad status %d", msg->info.status);

    const uint8_t  ep      = msg->info.dst_endpoint;
    const uint16_t cluster = msg->info.cluster;
    const uint16_t attr    = msg->attribute.id;
    void          *val     = msg->attribute.data.value;

    zn_status_led_blue_flash();

    /* ---- On/Off writes (EP10 pump, EP11 auto, EP12 mode) ---- */
    if (cluster == ESP_ZB_ZCL_CLUSTER_ID_ON_OFF && attr == ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID) {
        bool on = val ? *(bool *)val : false;
        switch (ep) {
        case EP_PUMP:
            zn_pump_set(on);
            break;
        case EP_AUTOWATER:
            zn_we_set_enabled(on);
            zn_settings()->auto_enabled = on;
            zn_pump_settings_save_field();
            break;
        default: break;
        }
        return ESP_OK;
    }

#if CONFIG_ZIGNODE_ENABLE_ZB_CONFIG_CLUSTER
    /* ---- custom config cluster 0xFC00 writes (all on EP10) ---- */
    if (cluster == PUMP_CFG_CLUSTER_ID && ep == EP_PUMP) {
        switch (attr) {
        case ATTR_MAX_RUNTIME_S:
            zn_settings()->max_runtime_s = *(uint16_t *)val; zn_pump_set_max_runtime_s(zn_settings()->max_runtime_s); break;
        case ATTR_MIN_OFF_TIME_S:
            zn_settings()->min_off_time_s = *(uint16_t *)val; zn_pump_set_min_off_time_s(zn_settings()->min_off_time_s); break;
        case ATTR_DRY_THRESHOLD:
            zn_settings()->dry_threshold_pct = *(uint8_t *)val; break;
        case ATTR_WET_THRESHOLD:
            zn_settings()->wet_threshold_pct = *(uint8_t *)val; break;
        case ATTR_AUTO_INTERVAL_S:
            zn_settings()->auto_interval_s = *(uint32_t *)val; break;   /* legacy: superseded by the rule table */
        case ATTR_AUTO_DURATION_S:
            zn_settings()->auto_duration_s = *(uint16_t *)val; break;   /* legacy: superseded by the rule table */
        case ATTR_MOIST_RAW_AIR:
            zn_settings()->moist_raw_air = *(uint16_t *)val;
            zn_moisture_set_calibration(zn_settings()->moist_raw_air, zn_settings()->moist_raw_water); break;
        case ATTR_MOIST_RAW_WATER:
            zn_settings()->moist_raw_water = *(uint16_t *)val;
            zn_moisture_set_calibration(zn_settings()->moist_raw_air, zn_settings()->moist_raw_water); break;
        case ATTR_PUMP_MODE: {
            pump_mode_t m = (pump_mode_t)(*(uint8_t *)val);
            if (m > PUMP_MODE_BOTH) m = PUMP_MODE_BOTH;
            zn_pump_set_mode(m);
            zn_moisture_on_mode_change(m);
            zn_settings()->mode = m;
            zn_event_log_add(EVT_MODE_CHANGE, (uint16_t)m);
            break;
        }
        case ATTR_IR_NEC: {
            uint32_t code = *(uint32_t *)val;   /* (address<<16)|command */
            zn_ir_send_nec((uint16_t)(code >> 16), (uint16_t)(code & 0xFFFF));
            zn_event_log_add(EVT_IR_SENT, (uint16_t)(code & 0xFFFF));
            return ESP_OK;                      /* transient action — do not persist */
        }
        case ATTR_PUMP_PULSE_S: {
            /* The safe way to water from a network: see ATTR_PUMP_PULSE_S in zigbee_device.h for
             * why this is not an on/off. Everything here goes through zn_pump_run_for(), the same
             * choke-point the panel, the wheel and the voice unit use, so the interlocks and the
             * runtime cap apply identically no matter which of them asked. */
            uint16_t want = *(uint16_t *)val;
            if (want == 0) want = CONFIG_ZIGNODE_ZB_PULSE_S;   /* the one-tap dose */

            const bool extending = zn_pump_is_on();
            const esp_err_t e = zn_pump_run_for(want, true);
            if (e == ESP_OK) {
                ESP_LOGI(TAG, "zigbee pulse: %s %us", extending ? "extend by" : "run for",
                         (unsigned)want);
            } else {
                /* Name the refusal. "Nothing happened" over a mesh is indistinguishable from a
                 * command that never arrived, and the two want completely different responses. */
                const uint8_t fl = zn_pump_status_flags();
                ESP_LOGW(TAG, "zigbee pulse refused: %s",
                         fl & PUMP_FLAG_INHIBITED    ? "update staged"
                       : fl & PUMP_FLAG_DRYRUN_BLOCK ? "dry-run block"
                       : fl & PUMP_FLAG_COOLDOWN     ? "cooldown"
                                                     : "cap spent or not permitted");
            }
            return ESP_OK;                      /* transient action — do not persist */
        }
#if CONFIG_ZIGNODE_ENABLE_EVENTLOG
        /* ---- watering engine: external moisture + program globals ---- */
        case ATTR_EXT_MOISTURE: {
            uint8_t v = *(uint8_t *)val;
            /* 0xFF (or anything > 100) invalidates the source. HA MUST send 0xFF when its
             * sensor is unavailable — sending 0 would read as bone dry and water. */
            zn_we_publish_moisture(ZN_MSRC_EXT_WRITE, (v > 100) ? -1 : (int)v);
            return ESP_OK;                       /* transient reading — not persisted */
        }
        case ATTR_DAILY_BUDGET_S: case ATTR_DAILY_MAX_RUNS: case ATTR_GLOBAL_MIN_GAP:
        case ATTR_MOIST_MAX_AGE:  case ATTR_ACTIVE_PROFILE: case ATTR_PROGRAM_FLAGS:
        case ATTR_BOOT_GRACE_S: {
            zn_wp_program_t pr; zn_wp_get(&pr);
            switch (attr) {
            case ATTR_DAILY_BUDGET_S: pr.daily_budget_s     = *(uint16_t *)val; break;
            case ATTR_DAILY_MAX_RUNS: pr.daily_max_runs      = *(uint8_t  *)val; break;
            case ATTR_GLOBAL_MIN_GAP: pr.global_min_gap_min  = *(uint16_t *)val; break;
            case ATTR_MOIST_MAX_AGE:  pr.moist_max_age_min   = *(uint16_t *)val; break;
            case ATTR_ACTIVE_PROFILE: pr.active_profile      = *(uint8_t  *)val; break;
            case ATTR_PROGRAM_FLAGS:  pr.flags               = *(uint8_t  *)val; break;
            case ATTR_BOOT_GRACE_S:   pr.boot_grace_s        = *(uint16_t *)val; break;
            default: break;
            }
            uint8_t bad = 0xFF;
            esp_err_t r = zn_wp_put(&pr, &bad);
            if (r != ESP_OK) ESP_LOGW(TAG, "program write 0x%04x rejected", attr);
            else zb_publish_serial();
            return r;
        }

        /* ---- rule editor ---- */
        case ATTR_RULE_SELECT:
            zb_stage_load(*(uint8_t *)val);
            return ESP_OK;
        case ATTR_RULE_ENABLED:     s_stage.enabled         = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_TRIGGER:     s_stage.trigger         = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_ACTION:      s_stage.action          = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_PROFILES:    s_stage.profile_mask    = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_TOD_MIN:     s_stage.tod_min         = *(uint16_t *)val; goto stage_touched;
        case ATTR_RULE_DOW_MASK:    s_stage.dow_mask        = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_EVERY_MIN:   s_stage.every_min       = *(uint16_t *)val; goto stage_touched;
        case ATTR_RULE_MIN_GAP_MIN: s_stage.min_gap_min     = *(uint16_t *)val; goto stage_touched;
        case ATTR_RULE_BUDGET_S:    s_stage.budget_s        = *(uint16_t *)val; goto stage_touched;
        case ATTR_RULE_COND_FLAGS:  s_stage.cond_flags      = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_MOIST_BELOW: s_stage.moist_below_pct = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_MOIST_STOP:  s_stage.moist_stop_pct  = *(uint8_t  *)val; goto stage_touched;
        case ATTR_RULE_PULSE_S:     s_stage.pulse_s         = *(uint16_t *)val; goto stage_touched;
        case ATTR_RULE_SOAK_S:      s_stage.soak_s          = *(uint16_t *)val; goto stage_touched;
        case ATTR_RULE_MAX_PULSES:  s_stage.max_pulses      = *(uint8_t  *)val; goto stage_touched;
        stage_touched: {
            /* publish the validator verdict so HA can show it BEFORE committing */
            uint8_t v = (uint8_t)zn_wp_validate_rule(&s_stage);
            esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID,
                                         ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ATTR_RULE_VALID, &v, false);
            return ESP_OK;                        /* staging only — engine untouched */
        }
        case ATTR_RULE_COMMIT: {
            uint8_t op = *(uint8_t *)val;
            if (op == 2) { zb_stage_load(s_stage_idx); return ESP_OK; }          /* discard */
            if (op == 3) {                                                       /* delete  */
                /* Blank the editor AND store it, so "clear the slot" really deletes the rule
                 * instead of only emptying the staging copy. An all-zero rule is valid by
                 * definition (disabled + no action), so this cannot be rejected. */
                memset(&s_stage, 0, sizeof(s_stage));
                s_stage.moist_stop_pct = 100; s_stage.tod_catchup_min = 30;
                zb_stage_publish();
            }
            if (op != 1 && op != 3) return ESP_OK;
            esp_err_t r = zn_wp_rule_put(s_stage_idx, &s_stage);
            uint8_t v = (r == ESP_OK) ? 0 : (uint8_t)zn_wp_validate_rule(&s_stage);
            esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID,
                                         ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ATTR_RULE_VALID, &v, false);
            if (r == ESP_OK) {
                zn_event_log_add(EVT_MODE_CHANGE, (uint16_t)(0x4000 | s_stage_idx));
                zb_publish_serial();
            }
            return r;
        }
        case ATTR_WEB_NOW: {
            const bool on = (*(uint8_t *)val) != 0;
            esp_err_t r = on ? zn_web_start() : (zn_web_stop(), ESP_OK);
            ESP_LOGW(TAG, "web panel %s now: %s", on ? "start" : "stop", esp_err_to_name(r));
            return r;                            /* transient — autostart is the stored one */
        }
        case ATTR_WEB_AUTOSTART:
            return zn_web_set_autostart((*(uint8_t *)val) != 0);

        case ATTR_ZED_POLL_S: {
#if defined(CONFIG_ZB_ZED)
            uint16_t s = *(uint16_t *)val;
            if (s == 0) return ESP_ERR_INVALID_ARG;
            esp_zb_set_default_long_poll_interval((uint32_t)s * 1000u);
            ESP_LOGW(TAG, "parent poll interval -> %us (%.1f/min, until reboot)",
                     (unsigned)s, 60.0 / (double)s);
            return ESP_OK;                       /* deliberately not persisted */
#else
            ESP_LOGW(TAG, "poll interval ignored: this build is a Router, not an End Device");
            return ESP_ERR_NOT_SUPPORTED;
#endif
        }
        case ATTR_WIFI_WINDOW: {
            /* Minutes to stay reachable over HTTP; 0 closes it now. The module clamps to the
             * configured maximum and refuses outright while the pump is running. */
            uint16_t minutes = *(uint16_t *)val;
            esp_err_t r = zn_wifi_open(minutes);
            if (r != ESP_OK) ESP_LOGW(TAG, "wifi window %u min refused: %s",
                                      (unsigned)minutes, esp_err_to_name(r));
            return r;                            /* transient command — not persisted */
        }
        case ATTR_RUN_RULE_NOW:
            return zn_we_run_rule_now(*(uint8_t *)val);

        case ATTR_EVTLOG_SELECT: {
            uint16_t idx = *(uint16_t *)val;
            event_rec_t r;
            uint16_t cnt = zn_event_log_count();
            uint32_t entry = 0, tms = 0;
            if (zn_event_log_get(idx, &r)) {
                entry = ((uint32_t)r.type << 24) | ((uint32_t)r.boot << 16) | r.arg;
                tms   = r.uptime_s;
            }
            /* we are already in the Zigbee stack task (action handler) — set directly */
            esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ATTR_EVTLOG_COUNT, &cnt, false);
            esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ATTR_EVTLOG_ENTRY, &entry, false);
            esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ATTR_EVTLOG_TIME, &tms, false);
            return ESP_OK;   /* readout cursor — not persisted */
        }
#endif
        default:
            return ESP_OK;   /* unknown / read-only attr */
        }
        zn_pump_settings_save_field();
        ESP_LOGI(TAG, "config attr 0x%04x updated", attr);
        return ESP_OK;
    }
#endif /* CONFIG_ZIGNODE_ENABLE_ZB_CONFIG_CLUSTER */

    return ESP_OK;
}

#if CONFIG_ZIGNODE_ENABLE_OTA
/* OTA image handling — adapted from esp_zigbee_ota/ota_client. VERIFY field names. */
static const esp_partition_t *s_ota_part = NULL;
static esp_ota_handle_t       s_ota_handle = 0;

static esp_timer_handle_t s_ota_stall_wd = NULL;

/* ZBOSS hands us the file with the 56-byte OTA header already stripped — but NOT the
 * sub-element prologue. The first six bytes of the first RECEIVE are the ZCL tag id and tag
 * length; the ESP application image starts only after them. Feeding those six bytes to
 * esp_ota_write() makes it reject the image outright:
 *
 *     E esp_ota_ops: OTA image has invalid magic byte (expected 0xE9, saw 0x00)
 *
 * (0x00 being the low byte of tag id 0x0000 — measured on esp-zigbee-lib 1.6.x, not guessed.)
 * Removing the sub-element from the .ota file instead would be the wrong fix: the file would
 * no longer be a valid ZCL OTA image and the coordinator's own parser would reject it. So
 * parse the prologue here, and write exactly the number of bytes it declares. */
#define OTA_SUBELEMENT_PROLOGUE 6
#define OTA_TAG_UPGRADE_IMAGE   0x0000

static uint8_t  s_ota_pro[OTA_SUBELEMENT_PROLOGUE];
static uint8_t  s_ota_pro_len   = 0;
static uint32_t s_ota_remaining = 0;

/* Give the pump back if a download dies without the coordinator telling us. Only touches the
 * lock: the OTA handle is closed from the Zigbee task (the next START), because the esp_timer
 * task's stack is not sized for flash work. */
static void ota_stall_cb(void *arg)
{
    (void)arg;
    if (zn_pump_is_inhibited()) {
        ESP_LOGW(TAG, "OTA stalled — releasing the pump lock");
        zn_event_log_add(EVT_OTA, ZN_OTA_EVT_STALLED);
        zn_pump_inhibit(false, "ota");
    }
}

/* (Re)arm the stall watchdog — every received block counts as progress. */
static void ota_stall_rearm(void)
{
    if (!s_ota_stall_wd) {
        const esp_timer_create_args_t args = {.callback = ota_stall_cb, .name = "ota_stall"};
        if (esp_timer_create(&args, &s_ota_stall_wd) != ESP_OK) return;
    }
    esp_timer_stop(s_ota_stall_wd);      /* ESP_ERR_INVALID_STATE if idle — don't care */
    esp_timer_start_once(s_ota_stall_wd,
                         (uint64_t)CONFIG_ZIGNODE_OTA_STALL_TIMEOUT_S * 1000000ULL);
}

/* Release everything a failed or finished download was holding. */
static void ota_release(uint16_t why)
{
    if (s_ota_stall_wd) esp_timer_stop(s_ota_stall_wd);
    if (s_ota_handle) { esp_ota_abort(s_ota_handle); s_ota_handle = 0; }
    s_ota_part = NULL;
    if (why) zn_event_log_add(EVT_OTA, why);
    zn_pump_inhibit(false, "ota");
}

static esp_err_t on_ota_value(const esp_zb_zcl_ota_upgrade_value_message_t *msg)
{
    ESP_RETURN_ON_FALSE(msg, ESP_FAIL, TAG, "empty ota msg");
    if (msg->info.status != ESP_ZB_ZCL_STATUS_SUCCESS) {
        ESP_LOGW(TAG, "OTA msg status %d — ignoring", msg->info.status);
        return ESP_OK;
    }
    switch (msg->upgrade_status) {
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_START:
        /* Never take an image while water is flowing. The update lands via a reboot, and a
         * reset leaves the relay's active-LOW line floating rather than driven off, so the
         * pump could keep running across the restart. Refusing is kinder than cutting a
         * watering cycle short — the coordinator can offer the image again in a moment. */
        if (zn_pump_is_on()) {
            ESP_LOGW(TAG, "OTA refused: pump is running");
            zn_event_log_add(EVT_OTA, ZN_OTA_EVT_REFUSED);
            return ESP_FAIL;
        }
        if (s_ota_handle) { esp_ota_abort(s_ota_handle); s_ota_handle = 0; }  /* stalled attempt */
        s_ota_pro_len = 0; s_ota_remaining = 0;
        s_ota_part = esp_ota_get_next_update_partition(NULL);
        ESP_RETURN_ON_FALSE(s_ota_part, ESP_FAIL, TAG, "no OTA partition");
        ESP_RETURN_ON_ERROR(esp_ota_begin(s_ota_part, OTA_WITH_SEQUENTIAL_WRITES, &s_ota_handle), TAG, "ota_begin");
        zn_pump_inhibit(true, "ota");
        ota_stall_rearm();
        zn_event_log_add(EVT_OTA, ZN_OTA_EVT_START);
        ESP_LOGI(TAG, "OTA start -> %s (pump locked)", s_ota_part->label);
        break;
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_RECEIVE:
        if (msg->payload_size && msg->payload) {
            const uint8_t *p = (const uint8_t *)msg->payload;
            size_t n = msg->payload_size;

            /* Consume the sub-element prologue before anything reaches the flash. It can
             * straddle two blocks, so keep partial state instead of assuming block 1 has it. */
            if (s_ota_pro_len < OTA_SUBELEMENT_PROLOGUE) {
                size_t want = OTA_SUBELEMENT_PROLOGUE - s_ota_pro_len;
                size_t take = (n < want) ? n : want;
                memcpy(s_ota_pro + s_ota_pro_len, p, take);
                s_ota_pro_len = (uint8_t)(s_ota_pro_len + take);
                p += take; n -= take;

                if (s_ota_pro_len == OTA_SUBELEMENT_PROLOGUE) {
                    uint16_t tag = (uint16_t)(s_ota_pro[0] | (s_ota_pro[1] << 8));
                    s_ota_remaining = (uint32_t)s_ota_pro[2] | ((uint32_t)s_ota_pro[3] << 8) |
                                      ((uint32_t)s_ota_pro[4] << 16) | ((uint32_t)s_ota_pro[5] << 24);
                    if (tag != OTA_TAG_UPGRADE_IMAGE || s_ota_remaining == 0) {
                        ESP_LOGE(TAG, "OTA sub-element is not an upgrade image (tag 0x%04x, %lu bytes)",
                                 tag, (unsigned long)s_ota_remaining);
                        ota_release(ZN_OTA_EVT_ABORTED);
                        return ESP_ERR_INVALID_ARG;
                    }
                    ESP_LOGI(TAG, "OTA image: %lu bytes", (unsigned long)s_ota_remaining);
                }
            }
            if (n > s_ota_remaining) n = s_ota_remaining;   /* ignore any trailing sub-element */
            if (n) {
                esp_err_t err = esp_ota_write(s_ota_handle, p, n);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "ota_write failed: %s", esp_err_to_name(err));
                    ota_release(ZN_OTA_EVT_ABORTED);
                    return err;
                }
                s_ota_remaining -= n;
            }
        }
        ota_stall_rearm();
        break;
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_APPLY:
        ESP_LOGI(TAG, "OTA apply");
        break;
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_ABORT:
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_ERROR:
        ESP_LOGW(TAG, "OTA aborted by the server — pump unlocked");
        ota_release(ZN_OTA_EVT_ABORTED);
        break;
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_FINISH: {
        if (s_ota_stall_wd) esp_timer_stop(s_ota_stall_wd);
        esp_err_t err = esp_ota_end(s_ota_handle);
        s_ota_handle = 0;                         /* consumed either way */
        if (err == ESP_OK) err = esp_ota_set_boot_partition(s_ota_part);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "OTA finish failed: %s", esp_err_to_name(err));
            ota_release(ZN_OTA_EVT_ABORTED);      /* keep running the image we have */
            return err;
        }
        zn_event_log_add(EVT_OTA, ZN_OTA_EVT_APPLYING);
        zn_pump_set(false);                       /* belt and braces before the reboot */
        ESP_LOGW(TAG, "OTA finished — rebooting into %s", s_ota_part->label);
        esp_restart();
        break;
    }
    default:
        break;
    }
    return ESP_OK;
}
#endif /* CONFIG_ZIGNODE_ENABLE_OTA */


/* A bound sensor reporting soil moisture straight to us. No source filtering beyond the
 * cluster: a device only reports here because someone deliberately bound it, and that binding
 * IS the filter. Values arrive in centi-percent, same convention as humidity. */
static esp_err_t on_report_attr(const esp_zb_zcl_report_attr_message_t *msg)
{
    if (!msg || msg->status != ESP_ZB_ZCL_STATUS_SUCCESS) return ESP_OK;
    if (msg->cluster != ZN_ZCL_CLUSTER_ID_SOIL_MOISTURE) return ESP_OK;
    if (msg->attribute.id != ZN_ZCL_ATTR_SOIL_MEASURED_VALUE) return ESP_OK;
    if (!msg->attribute.data.value) return ESP_OK;

    const uint16_t centi = *(uint16_t *)msg->attribute.data.value;
    int pct = (int)(centi / 100u);
    if (pct > 100) pct = 100;

    ESP_LOGI(TAG, "bound soil sensor 0x%04x/%u: %d%%",
             msg->src_address.u.short_addr, msg->src_endpoint, pct);
    zn_we_publish_moisture(ZN_MSRC_ZB_BOUND, pct);
    return ESP_OK;
}

/* The only read we ever issue is the coordinator's clock, so anything else here is someone
 * else's answer and is ignored rather than guessed at. */
static esp_err_t on_read_attr_resp(const esp_zb_zcl_cmd_read_attr_resp_message_t *msg)
{
    if (!msg || msg->info.status != ESP_ZB_ZCL_STATUS_SUCCESS) return ESP_OK;
    if (msg->info.cluster != ESP_ZB_ZCL_CLUSTER_ID_TIME) return ESP_OK;

    /* This is the coordinator answering our Time read: time the round-trip and note that the
     * coordinator just talked to us — the device-side "Home Assistant still sees me" signal. */
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_coord_req_ms) {
        uint32_t d = now_ms - s_coord_req_ms;              /* unsigned: wrap-safe */
        if (d <= 60000) {
            s_coord_rtt_last = (uint16_t)d;
            if (d < s_coord_rtt_min) s_coord_rtt_min = (uint16_t)d;
            if (d > s_coord_rtt_max) s_coord_rtt_max = (uint16_t)d;
            s_coord_rtt_sum += d;
            s_coord_replies++;
        }
        s_coord_req_ms = 0;
    }
    s_coord_resp_ms = now_ms;

    for (const esp_zb_zcl_read_attr_resp_variable_t *v = msg->variables; v; v = v->next) {
        if (v->status != ESP_ZB_ZCL_STATUS_SUCCESS) continue;
        if (v->attribute.id != ESP_ZB_ZCL_ATTR_TIME_TIME_ID) continue;
        if (!v->attribute.data.value) continue;
        zn_time_from_zigbee(*(uint32_t *)v->attribute.data.value);
    }
    return ESP_OK;
}

static esp_err_t zb_action_handler(esp_zb_core_action_callback_id_t callback_id, const void *message)
{
    switch (callback_id) {
    case ESP_ZB_CORE_SET_ATTR_VALUE_CB_ID:
        return on_set_attr((const esp_zb_zcl_set_attr_value_message_t *)message);
    case ESP_ZB_CORE_CMD_READ_ATTR_RESP_CB_ID:
        return on_read_attr_resp((const esp_zb_zcl_cmd_read_attr_resp_message_t *)message);
    case ESP_ZB_CORE_REPORT_ATTR_CB_ID:
        return on_report_attr((const esp_zb_zcl_report_attr_message_t *)message);
#if CONFIG_ZIGNODE_ENABLE_OTA
    case ESP_ZB_CORE_OTA_UPGRADE_VALUE_CB_ID:
        return on_ota_value((const esp_zb_zcl_ota_upgrade_value_message_t *)message);
#endif
    default:
        ESP_LOGD(TAG, "unhandled zb action 0x%x", callback_id);
        return ESP_OK;
    }
}

/* ---------------------------------------------------------------------------
 * Commissioning signal handler (adapted from HA_on_off_light, CC0-1.0)
 * ------------------------------------------------------------------------- */
static void bdb_start_top_level_commissioning_cb(uint8_t mode_mask)
{
    ESP_ERROR_CHECK(esp_zb_bdb_start_top_level_commissioning(mode_mask));
}

void esp_zb_app_signal_handler(esp_zb_app_signal_t *signal_struct)
{
    uint32_t *p_sg_p = signal_struct->p_app_signal;
    esp_err_t err_status = signal_struct->esp_err_status;
    esp_zb_app_signal_type_t sig_type = *p_sg_p;

    switch (sig_type) {
    case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "stack initialized, starting commissioning");
        esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
        break;

    case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (err_status == ESP_OK) {
            if (esp_zb_bdb_is_factory_new()) {
                ESP_LOGI(TAG, "not joined — steering to a network");
                zn_status_led_set(LED_STATE_JOINING);
                esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
            } else {
                ESP_LOGI(TAG, "rejoined existing network (PAN 0x%04hx)", esp_zb_get_pan_id());
                s_stack_started = true;
            zn_time_request_zigbee();      /* a schedule is useless without a clock */
                configure_reporting();   /* re-apply reporting cadence on every boot/rejoin */
                zn_status_led_set(zn_pump_is_on() ? LED_STATE_PUMPING : LED_STATE_JOINED_IDLE);
                zn_zigbee_report_pump(zn_pump_is_on(), zn_pump_status_flags());
            }
        } else {
            ESP_LOGW(TAG, "stack start failed (%s), retrying", esp_err_to_name(err_status));
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_INITIALIZATION, 1000);
        }
        break;

    case ESP_ZB_BDB_SIGNAL_STEERING:
        if (err_status == ESP_OK) {
            ESP_LOGI(TAG, "joined network (PAN 0x%04hx, ch %d)", esp_zb_get_pan_id(), esp_zb_get_current_channel());
            s_stack_started = true;
            zn_time_request_zigbee();      /* a schedule is useless without a clock */
            configure_reporting();
            zn_status_led_set(LED_STATE_JOINED_IDLE);
            zn_zigbee_report_pump(zn_pump_is_on(), zn_pump_status_flags());
        } else {
            ESP_LOGW(TAG, "steering failed (%s), retrying in 1s", esp_err_to_name(err_status));
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_NETWORK_STEERING, 1000);
        }
        break;

    default:
        ESP_LOGD(TAG, "zdo signal 0x%x, status %s", sig_type, esp_err_to_name(err_status));
        break;
    }
}

/* ---------------------------------------------------------------------------
 * Zigbee main task
 * ------------------------------------------------------------------------- */
static void esp_zb_task(void *arg)
{
#if defined(CONFIG_ZB_ZCZR)
    esp_zb_cfg_t zb_nwk_cfg = ESP_ZB_ZR_CONFIG();     /* mains-powered Router */
#else
    esp_zb_cfg_t zb_nwk_cfg = ESP_ZB_ZED_CONFIG();    /* End Device (receiver stays on) */
#endif
    esp_zb_init(&zb_nwk_cfg);

#if defined(CONFIG_ZB_ZED)
    /* How often we ask the parent for anything it buffered, and keep it from aging us out.
     * Not command latency: this firmware never calls esp_zb_sleep_enable(), so the receiver
     * stays on and commands arrive immediately either way.
     *
     * The header marks this "used internally by the SDK", and there is no other lever in
     * esp-zigbee-lib 1.6.x — the ZCL Poll Control cluster only lets a *coordinator* dictate
     * the rate to us. It works; if a future SDK exposes something better, prefer that. */
    const uint32_t poll_ms = poll_interval_ms();
    esp_zb_set_default_long_poll_interval(poll_ms);
    ESP_LOGI(TAG, "End Device: polling the parent every %lu ms (%.1f/min)",
             (unsigned long)poll_ms, 60000.0 / (double)poll_ms);
#endif

#if CONFIG_ZB_DEBUG_MODE
    zb_esp_trace_config(4, 0x0000004CU);   /* MAC|NWK|ZDO — join diagnostics */
    ESP_LOGW(TAG, "ZBOSS trace ON (level 4, mask 0x4C) — DEBUG build");
#endif

    esp_zb_ep_list_t *ep_list = build_endpoints();
    esp_zb_device_register(ep_list);
    esp_zb_core_action_handler_register(zb_action_handler);

    /* Pin the join scan to our channel. Mirror the mask into the SECONDARY set too, so a
     * failed primary scan does NOT silently fall back to ALL_CHANNELS and join some other
     * coordinator on a different channel. */
    esp_zb_set_primary_network_channel_set(s_id.channel_mask);
    esp_zb_set_secondary_network_channel_set(s_id.channel_mask);

    /* Accept a parent regardless of link quality. Without this the stack rejects the
     * coordinator's beacon below the default LQI 32 and steering loops on ESP_FAIL with
     * the coordinator seeing nothing (esp-zigbee-sdk #363). */
    esp_zb_secur_network_min_join_lqi_set((uint8_t)CONFIG_ZIGNODE_ZB_MIN_JOIN_LQI);

    /* Lengthen the active scan (default BDB duration 3). ZBOSS traces showed the scan
     * returning MAC_NO_BEACON / network_count 0 on a congested channel 11 (Wi-Fi overlap
     * + a large mesh) even right next to the coordinator — the beacon request loses CCA or
     * the reply is lost in the noise. A longer dwell per channel gives the beacon exchange
     * more attempts to land. Duration 5 ~= 0.5 s on our single pinned channel. */
    esp_zb_bdb_set_scan_duration(5);

    ESP_LOGI(TAG, "join config: primary/secondary channel mask 0x%08" PRIx32 ", min-join-LQI %d",
             (uint32_t)s_id.channel_mask, esp_zb_secur_network_min_join_lqi_get());

    ESP_ERROR_CHECK(esp_zb_start(false));
    esp_zb_stack_main_loop();
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */
esp_err_t zn_zigbee_device_start(const zn_zb_identity_t *id)
{
    s_id = id ? *id : (zn_zb_identity_t){0};
    if (!s_id.ota_manufacturer) s_id.ota_manufacturer = OTA_UPGRADE_MANUFACTURER;
    if (!s_id.ota_image_type)   s_id.ota_image_type   = OTA_UPGRADE_IMAGE_TYPE;
    if (!s_id.ota_file_version) s_id.ota_file_version = OTA_UPGRADE_FILE_VERSION;
    if (!s_id.channel_mask)     s_id.channel_mask     = PUMP_CHANNEL_MASK;
    zcl_str(s_manuf,   sizeof(s_manuf),   s_id.manufacturer, ZB_MANUF_NAME);
    zcl_str(s_model,   sizeof(s_model),   s_id.model,        ZB_MODEL_NAME);
    zcl_str(s_swbuild, sizeof(s_swbuild), s_id.sw_build_id,  ZB_SW_BUILD_ID);
    ESP_LOGI(TAG, "identity: %s / %s, sw %s; OTA mfr 0x%04x type 0x%04x ver 0x%08lx",
             s_manuf + 1, s_model + 1, s_swbuild + 1,
             s_id.ota_manufacturer, s_id.ota_image_type, (unsigned long)s_id.ota_file_version);

    esp_zb_platform_config_t config = {
        .radio_config = ESP_ZB_DEFAULT_RADIO_CONFIG(),
        .host_config  = ESP_ZB_DEFAULT_HOST_CONFIG(),
    };
    ESP_RETURN_ON_ERROR(esp_zb_platform_config(&config), TAG, "platform config");
    xTaskCreate(esp_zb_task, "zb_main", 8192, NULL, 5, NULL);
    return ESP_OK;
}

void zn_zigbee_netinfo(uint16_t *pan_id, uint16_t *short_addr, uint8_t *channel,
                       uint32_t *poll_ms)
{
    if (pan_id)     *pan_id     = s_stack_started ? esp_zb_get_pan_id() : 0;
    if (short_addr) *short_addr = s_stack_started ? esp_zb_get_short_address() : 0xFFFF;
    if (channel)    *channel    = s_stack_started ? esp_zb_get_current_channel() : 0;
    if (poll_ms) {
#if defined(CONFIG_ZB_ZED)
        /* The setter's header says milliseconds; the getter's says nothing. Measured: setting
         * 5000 reads back as 5000000, so the getter returns MICROseconds. Convert here rather
         * than leaking a units mismatch into every caller. */
        *poll_ms = esp_zb_get_default_long_poll_interval() / 1000u;
#else
        *poll_ms = 0;                 /* a Router does not poll a parent */
#endif
    }
}

/* Walk the neighbour table for the one entry that is our parent (the router/coordinator this
 * End Device attaches to) and read back its link quality. Runs under esp_zb_lock because it is
 * called from the web thread, not the Zigbee task. Returns false if we have no parent yet. */
static bool zb_parent_link(uint16_t *pshort, uint8_t *plqi, int8_t *prssi)
{
    bool found = false;
    esp_zb_nwk_info_iterator_t it = 0;
    esp_zb_nwk_neighbor_info_t nb;

    esp_zb_lock_acquire(portMAX_DELAY);
    while (esp_zb_nwk_get_next_neighbor(&it, &nb) == ESP_OK) {
        if (nb.relationship == ESP_ZB_NWK_RELATIONSHIP_PARENT) {
            if (pshort) *pshort = nb.short_addr;
            if (plqi)   *plqi   = nb.lqi;
            if (prssi)  *prssi  = nb.rssi;
            found = true;
            break;
        }
    }
    esp_zb_lock_release();
    return found;
}

void zn_zigbee_linkinfo(zn_zb_link_t *o)
{
    if (!o) return;
    memset(o, 0, sizeof(*o));

    if (!s_stack_started) { o->coord_last_age_s = UINT32_MAX; return; }

    o->parent_found = zb_parent_link(&o->parent_short, &o->parent_lqi, &o->parent_rssi);
    o->recent_rssi  = esp_ieee802154_get_recent_rssi();
    o->recent_lqi   = esp_ieee802154_get_recent_lqi();

    o->rtt_last_ms  = s_coord_rtt_last;
    o->rtt_min_ms   = (s_coord_rtt_min == 0xFFFF) ? 0 : s_coord_rtt_min;
    o->rtt_max_ms   = s_coord_rtt_max;
    o->rtt_avg_ms   = s_coord_replies ? (uint16_t)(s_coord_rtt_sum / s_coord_replies) : 0;
    o->coord_replies    = s_coord_replies;
    o->coord_last_age_s = s_coord_resp_ms
                        ? ((uint32_t)(esp_timer_get_time() / 1000) - s_coord_resp_ms) / 1000
                        : UINT32_MAX;
}

/* Ask the coordinator for the ZCL Time attribute. Addressed to the coordinator explicitly
 * (short 0x0000, endpoint 1) rather than broadcast: the answer only matters from the one node
 * that is expected to know, and Zigbee2MQTT answers this cluster. */
void zn_time_request_zigbee(void)
{
    if (!s_stack_started) return;

    static uint16_t attr = ESP_ZB_ZCL_ATTR_TIME_TIME_ID;
    esp_zb_zcl_read_attr_cmd_t req = {
        .zcl_basic_cmd = {
            .dst_addr_u.addr_short = 0x0000,
            .dst_endpoint          = 1,
            .src_endpoint          = EP_PUMP,
        },
        .address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT,
        .clusterID    = ESP_ZB_ZCL_CLUSTER_ID_TIME,
        .attr_number  = 1,
        .attr_field   = &attr,
    };
    s_coord_req_ms = (uint32_t)(esp_timer_get_time() / 1000);   /* start the round-trip clock */
    esp_zb_lock_acquire(portMAX_DELAY);
    esp_zb_zcl_read_attr_cmd_req(&req);
    esp_zb_lock_release();
}

bool zn_zigbee_is_joined(void)
{
    /* s_stack_started is set from the commissioning handler on a successful rejoin or
     * steering, and only then — so it doubles as "we are on a network". */
    return s_stack_started;
}

void zn_zigbee_report_pump(bool on, uint8_t flags)
{
    if (!s_stack_started) return;
    uint8_t v = on ? 1 : 0;
    esp_zb_lock_acquire(portMAX_DELAY);
    esp_zb_zcl_set_attribute_val(EP_PUMP, ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, &v, false);
#if CONFIG_ZIGNODE_ENABLE_ZB_CONFIG_CLUSTER
    esp_zb_zcl_set_attribute_val(EP_PUMP, PUMP_CFG_CLUSTER_ID,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ATTR_STATUS_FLAGS, &flags, false);
#endif
    esp_zb_lock_release();
}

void zn_zigbee_report_auto(bool enabled)
{
    if (!s_stack_started) return;
    uint8_t v = enabled ? 1 : 0;
    esp_zb_lock_acquire(portMAX_DELAY);
    esp_zb_zcl_set_attribute_val(EP_AUTOWATER, ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID, &v, false);
    esp_zb_lock_release();
}

void zn_zigbee_report_moisture(int percent)
{
    if (!s_stack_started || percent < 0) return;
    uint16_t v = (uint16_t)(percent * 100);   /* 0x0405 MeasuredValue is centi-%RH */
    esp_zb_lock_acquire(portMAX_DELAY);
    esp_zb_zcl_set_attribute_val(EP_SOIL, ESP_ZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, 0x0000 /* MeasuredValue */, &v, false);
    esp_zb_lock_release();
}

void zn_zigbee_factory_reset(void)
{
    ESP_LOGW(TAG, "factory reset: stopping pump, clearing settings, leaving network");
    zn_event_log_add(EVT_FACTORY_RESET, 0);
    zn_status_led_set(LED_STATE_CONFIG);

    /* esp_zb_factory_reset() reboots, and a reboot with the pump latched ON keeps watering until
     * the next boot parks the pins — the same reason the OTA path stops it first. */
    zn_pump_set(false);

    /* The Zigbee call only clears zb_storage. Everything the user configured lives in the app's
     * own NVS namespace, so without this a "factory reset" left the pump settings, watering
     * program, Wi-Fi credentials and antenna choice fully intact — which is not what anyone means
     * by the words, and not what the button's own documentation promised. Erase BEFORE handing
     * over to the Zigbee stack, because that call does not return. */
    zn_settings_factory_erase();

    esp_zb_factory_reset();   /* leaves network, erases zb_storage, and reboots */
}

/* ---- module descriptor: Zigbee is the upstream reporter for broadcast events ----
 * .start is left explicit in zignode.c for now (the radio band moves into the registry in a
 * later stage). Every report_* call is a no-op until the stack is up, which is exactly what we
 * want because a broadcast can fire before zignode_start(). */
static void zb_on_event(const zn_event_t *ev)
{
    switch (ev->type) {
    case ZN_EV_PUMP:          zn_zigbee_report_pump(ev->pump.on, ev->pump.flags); break;
    case ZN_EV_MOISTURE:      zn_zigbee_report_moisture(ev->moisture.percent);    break;
    case ZN_EV_AUTO:          zn_zigbee_report_auto(ev->automation.enabled);      break;
    case ZN_EV_FACTORY_RESET: zn_zigbee_factory_reset();                          break;
    default: break;
    }
}

static esp_err_t zb_start(void)
{
    const zignode_config_t *c = zn_app_cfg();
    const zn_zb_identity_t id = {
        .manufacturer     = c->manufacturer,
        .model            = c->model,
        .sw_build_id      = c->sw_build_id,
        .ota_manufacturer = c->ota_manufacturer,
        .ota_image_type   = c->ota_image_type,
        .ota_file_version = c->ota_file_version,
        .channel_mask     = c->zb_channel_mask,
    };
    return zn_zigbee_device_start(&id);
}

const zn_module_t zn_mod_zigbee = { .name = "zigbee", .start = zb_start, .on_event = zb_on_event };
