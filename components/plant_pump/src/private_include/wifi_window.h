/*
 * wifi_window.h — Wi-Fi as a self-closing maintenance window (ESP32-C6 only).
 *
 * WHY A WINDOW AND NOT A PERMANENT STATION
 *   Espressif's own coexistence matrix (esp-idf/docs/en/api-guides/coexist.rst) grades, for a
 *   single C6:
 *       Wi-Fi STA connected + Zigbee **Router**  -> C1, "supported but the performance is
 *                                                   unstable"
 *       Wi-Fi SoftAP        + Zigbee Router      -> X, not supported
 *   and the 802.15.4 driver defaults to IEEE802154_LOW receive priority, so Wi-Fi preempts
 *   Zigbee reception. This device is a mains Router whose whole job is to answer "turn the
 *   pump off" — trading that away for a permanently reachable web page is a bad deal.
 *
 *   So Wi-Fi is OFF at boot and is opened on request for a few minutes: long enough to flash
 *   firmware or edit a program over HTTP, short enough that the radio is back to being a
 *   reliable Zigbee router the rest of the time. It closes itself, and it refuses to open
 *   while the pump is running (an update reboots the device; see docs/OTA.md).
 *
 *   CONFIG_PLANT_PUMP_WIFI_ALWAYS_ON exists for people who want the trade anyway, and says so.
 *
 * Credentials come from NVS first (so they can be changed without reflashing) and fall back to
 * Kconfig. Note that Kconfig values land in sdkconfig, which is gitignored here — do not put a
 * real password in sdkconfig.defaults, which is committed.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    PP_WIFI_OFF        = 0,  /* radio down — the normal state                        */
    PP_WIFI_CONNECTING = 1,
    PP_WIFI_CONNECTED  = 2,
    PP_WIFI_REFUSED    = 3,  /* asked to open while the pump was running              */
    PP_WIFI_FAILED     = 4,  /* no credentials, or could not associate                */
    PP_WIFI_DISABLED   = 5,  /* not built in (H2, or CONFIG_PLANT_PUMP_ENABLE_WIFI=n) */
} pp_wifi_state_t;

/* Prepare the module. Does NOT bring the radio up (except when ALWAYS_ON is configured).
 * Safe to call on a build without Wi-Fi — it is a no-op that reports PP_WIFI_DISABLED. */
esp_err_t pp_wifi_init(void);

/* Open the maintenance window for `minutes` (clamped to the configured maximum); 0 closes it
 * now. Refuses with ESP_ERR_INVALID_STATE while the pump is running. */
esp_err_t pp_wifi_open(uint16_t minutes);
void      pp_wifi_close(void);

pp_wifi_state_t pp_wifi_state(void);
uint32_t        pp_wifi_ip4(void);            /* network byte order; 0 when not connected */
uint16_t        pp_wifi_remaining_min(void);  /* 0 when closed or always-on               */

/* Link health as the DEVICE sees it, which is the view that matters: an external ping only
 * proves the path from wherever you happen to be standing. A background ICMP session runs
 * while Wi-Fi is up, aimed at CONFIG_PLANT_PUMP_PING_TARGET (empty = the DHCP gateway).
 * `rtt_ms` is the last round trip (0 = no reply yet); any pointer may be NULL. */
void pp_wifi_ping_stats(uint32_t *rtt_ms, uint32_t *sent, uint32_t *lost,
                        char *target, size_t target_len);

/* Round-trip spread and link churn. An average hides exactly the thing that matters when two
 * radios share one antenna: the worst case. */
void pp_wifi_link_stats(uint32_t *rtt_min, uint32_t *rtt_max, uint32_t *rtt_avg,
                        uint32_t *connects, uint32_t *drops, uint32_t *up_s);
