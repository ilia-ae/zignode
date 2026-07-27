/*
 * wifi_window.c — see wifi_window.h for why Wi-Fi is a window and not a permanent station.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "wifi_window.h"

#include "pp_internal.h"
#include "esp_log.h"

static const char *TAG = "wifi";

#if CONFIG_PLANT_PUMP_ENABLE_WIFI

#include <string.h>

#include "esp_check.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_coexist.h"
#include "nvs.h"

#include "pump_control.h"

#define NVS_NS          "plantpump"
#define NVS_KEY_SSID    "wifi_ssid"
#define NVS_KEY_PASS    "wifi_pass"
#define MAX_ASSOC_TRIES 5

static volatile pp_wifi_state_t s_state = PP_WIFI_OFF;
static volatile uint32_t        s_ip4;
static esp_timer_handle_t       s_close_timer;
static esp_netif_t             *s_netif;
static bool                     s_stack_ready;      /* netif + event loop + esp_wifi_init done */
static bool                     s_running;          /* esp_wifi_start() succeeded              */
static int                      s_tries;
static int64_t                  s_closes_at_us;

/* ---- credentials: NVS wins, Kconfig is the fallback ------------------------------------- */

static bool load_credentials(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    ssid[0] = pass[0] = '\0';

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = ssid_len;
        if (nvs_get_str(h, NVS_KEY_SSID, ssid, &n) != ESP_OK) ssid[0] = '\0';
        n = pass_len;
        if (nvs_get_str(h, NVS_KEY_PASS, pass, &n) != ESP_OK) pass[0] = '\0';
        nvs_close(h);
    }
    if (ssid[0] == '\0') {
        strlcpy(ssid, CONFIG_PLANT_PUMP_WIFI_SSID, ssid_len);
        strlcpy(pass, CONFIG_PLANT_PUMP_WIFI_PASSWORD, pass_len);
    }
    return ssid[0] != '\0';
}

/* ---- events ----------------------------------------------------------------------------- */

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    switch (id) {
    case WIFI_EVENT_STA_START:
        esp_wifi_connect();
        break;
    case WIFI_EVENT_STA_DISCONNECTED:
        s_ip4 = 0;
        if (s_state == PP_WIFI_OFF) break;              /* we are the ones closing it */
        if (++s_tries <= MAX_ASSOC_TRIES) {
            ESP_LOGW(TAG, "disconnected, retry %d/%d", s_tries, MAX_ASSOC_TRIES);
            esp_wifi_connect();
        } else {
            ESP_LOGE(TAG, "could not associate — closing the window");
            s_state = PP_WIFI_FAILED;
            pp_wifi_close();
        }
        break;
    default:
        break;
    }
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
    s_ip4   = e->ip_info.ip.addr;
    s_tries = 0;
    s_state = PP_WIFI_CONNECTED;
    ESP_LOGW(TAG, "window open: " IPSTR " for %u more minute(s)",
             IP2STR(&e->ip_info.ip), (unsigned)pp_wifi_remaining_min());
}

static void close_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "maintenance window expired");
    pp_wifi_close();
}

/* ---- lifecycle -------------------------------------------------------------------------- */

static esp_err_t stack_up_once(void)
{
    if (s_stack_ready) return ESP_OK;

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");

    /* The Zigbee stack creates the default loop too, and whichever runs first wins. */
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "event loop");
    }

    s_netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(s_netif, ESP_FAIL, TAG, "netif sta");

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL, NULL), TAG, "wifi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL, NULL), TAG, "ip events");

    /* Tell the coexistence arbiter that Wi-Fi and 802.15.4 share this radio. Without it the
     * two subsystems fight and Zigbee reception suffers far more than it has to. */
    err = esp_coex_wifi_i154_enable();
    if (err != ESP_OK) ESP_LOGW(TAG, "coexistence enable: %s", esp_err_to_name(err));

    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");

    s_stack_ready = true;
    return ESP_OK;
}

esp_err_t pp_wifi_init(void)
{
#if CONFIG_PLANT_PUMP_WIFI_ALWAYS_ON
    ESP_LOGW(TAG, "ALWAYS_ON is configured — Zigbee routing will be less reliable "
                  "(Espressif grades STA + Router as unstable)");
    return pp_wifi_open(0xFFFF);
#else
    ESP_LOGI(TAG, "ready; radio stays down until the maintenance window is opened");
    return ESP_OK;
#endif
}

esp_err_t pp_wifi_open(uint16_t minutes)
{
    if (minutes == 0) { pp_wifi_close(); return ESP_OK; }

    /* An update reboots the device, and a reboot with the pump latched on keeps watering
     * (docs/OTA.md). Refusing here means the window can never be the reason for that. */
    if (pp_pump_is_on()) {
        ESP_LOGW(TAG, "refused: the pump is running");
        s_state = PP_WIFI_REFUSED;
        return ESP_ERR_INVALID_STATE;
    }

    char ssid[33], pass[65];
    if (!load_credentials(ssid, sizeof(ssid), pass, sizeof(pass))) {
        ESP_LOGE(TAG, "no SSID configured (NVS '%s' or CONFIG_PLANT_PUMP_WIFI_SSID)", NVS_KEY_SSID);
        s_state = PP_WIFI_FAILED;
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(stack_up_once(), TAG, "wifi stack");

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wc), TAG, "sta config");

    s_tries = 0;
    s_state = PP_WIFI_CONNECTING;
    if (!s_running) {
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
        s_running = true;
    } else {
        esp_wifi_connect();
    }

    const uint16_t cap = CONFIG_PLANT_PUMP_WIFI_WINDOW_MAX_MIN;
    const uint16_t win = (minutes > cap) ? cap : minutes;

#if !CONFIG_PLANT_PUMP_WIFI_ALWAYS_ON
    if (!s_close_timer) {
        const esp_timer_create_args_t a = { .callback = close_cb, .name = "wifi_window" };
        ESP_RETURN_ON_ERROR(esp_timer_create(&a, &s_close_timer), TAG, "window timer");
    }
    esp_timer_stop(s_close_timer);
    ESP_RETURN_ON_ERROR(esp_timer_start_once(s_close_timer, (uint64_t)win * 60ULL * 1000000ULL),
                        TAG, "window timer start");
    s_closes_at_us = esp_timer_get_time() + (int64_t)win * 60 * 1000000;
    ESP_LOGW(TAG, "connecting to '%s'; window closes in %u min", ssid, (unsigned)win);
#else
    s_closes_at_us = 0;
    ESP_LOGW(TAG, "connecting to '%s' (always on)", ssid);
#endif
    return ESP_OK;
}

void pp_wifi_close(void)
{
    if (s_close_timer) esp_timer_stop(s_close_timer);
    s_closes_at_us = 0;
    s_ip4 = 0;

    /* Keep the state if it explains WHY we are closing (refused / failed), so the diagnostic
     * attribute still says something useful after the radio is down. */
    if (s_state == PP_WIFI_CONNECTING || s_state == PP_WIFI_CONNECTED) s_state = PP_WIFI_OFF;

    if (s_running) {
        esp_wifi_disconnect();
        esp_wifi_stop();          /* stop, not deinit: reopening is then a fraction of a second */
        s_running = false;
        ESP_LOGW(TAG, "window closed — radio is back to Zigbee only");
    }
}

pp_wifi_state_t pp_wifi_state(void) { return s_state; }
uint32_t        pp_wifi_ip4(void)   { return s_ip4; }

uint16_t pp_wifi_remaining_min(void)
{
    if (s_closes_at_us == 0) return 0;
    int64_t left = s_closes_at_us - esp_timer_get_time();
    if (left <= 0) return 0;
    return (uint16_t)((left + 59999999) / 60000000);   /* round up, so "1" means "less than a minute" */
}

#else  /* !CONFIG_PLANT_PUMP_ENABLE_WIFI ---------------------------------------------------- */

esp_err_t pp_wifi_init(void)
{
    ESP_LOGD(TAG, "not built in");
    return ESP_OK;
}
esp_err_t pp_wifi_open(uint16_t minutes) { (void)minutes; return ESP_ERR_NOT_SUPPORTED; }
void      pp_wifi_close(void) { }
pp_wifi_state_t pp_wifi_state(void) { return PP_WIFI_DISABLED; }
uint32_t        pp_wifi_ip4(void) { return 0; }
uint16_t        pp_wifi_remaining_min(void) { return 0; }

#endif
