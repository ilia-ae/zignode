/*
 * wifi_window.c — see wifi_window.h for why Wi-Fi is a window and not a permanent station.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "wifi_window.h"

#include "zn_internal.h"
#include "esp_log.h"

static const char *TAG = "wifi";

#if CONFIG_ZIGNODE_ENABLE_WIFI

#include <string.h>

#include "esp_check.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "mdns.h"          /* zignode.local — find the panel by name, not by DHCP IP */
#include "esp_coexist.h"
#include "nvs.h"
#include "ping/ping_sock.h"
#include "lwip/inet.h"

#include "pump_control.h"
#include "web_ui.h"
#include "zigbee_device.h"   /* zn_zigbee_is_joined() */

#define NVS_NS          "plantpump"
#define NVS_KEY_SSID    "wifi_ssid"
#define NVS_KEY_PASS    "wifi_pass"
#define MAX_ASSOC_TRIES 5

static volatile zn_wifi_state_t s_state = ZN_WIFI_OFF;
static volatile uint32_t        s_ip4;
static esp_timer_handle_t       s_close_timer;
static esp_netif_t             *s_netif;
static bool                     s_stack_ready;      /* netif + event loop + esp_wifi_init done */
static bool                     s_running;          /* esp_wifi_start() succeeded              */
static int                      s_tries;
static int64_t                  s_closes_at_us;
static bool                     s_held;        /* up with no auto-close; see ZN_WIFI_HOLD_OPEN */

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
        strlcpy(ssid, CONFIG_ZIGNODE_WIFI_SSID, ssid_len);
        strlcpy(pass, CONFIG_ZIGNODE_WIFI_PASSWORD, pass_len);
    }
    return ssid[0] != '\0';
}


/* ---- link health, measured from the device ---------------------------------------------- */

static esp_ping_handle_t s_ping;
static volatile uint32_t s_ping_rtt, s_ping_sent, s_ping_lost;
static char              s_ping_target[16];
static volatile uint32_t s_rtt_min = UINT32_MAX, s_rtt_max, s_rtt_sum, s_rtt_n;
static volatile uint32_t s_connects, s_drops;
static volatile int64_t  s_up_since_us;

static void ping_ok(esp_ping_handle_t hdl, void *args)
{
    (void)args;
    uint32_t rtt = 0;
    esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &rtt, sizeof(rtt));
    s_ping_rtt = rtt;
    s_ping_sent++;
    if (rtt < s_rtt_min) s_rtt_min = rtt;
    if (rtt > s_rtt_max) s_rtt_max = rtt;
    s_rtt_sum += rtt; s_rtt_n++;
}

static void ping_timeout(esp_ping_handle_t hdl, void *args)
{
    (void)hdl; (void)args;
    s_ping_rtt = 0;                 /* 0 reads as "no reply", not as "instant" */
    s_ping_sent++;
    s_ping_lost++;
}

static void ping_start(esp_netif_t *netif, const esp_netif_ip_info_t *ip)
{
    if (s_ping) return;

    ip_addr_t target = { 0 };
    const char *cfg = CONFIG_ZIGNODE_PING_TARGET;
    if (cfg[0] != '\0') {
        ip4_addr_set_u32(&target.u_addr.ip4, ipaddr_addr(cfg));
        strlcpy(s_ping_target, cfg, sizeof(s_ping_target));
    } else {
        /* No target configured: ping the gateway. It is the one host that must be reachable
         * for anything else to work, and it needs no configuration to find. */
        ip4_addr_set_u32(&target.u_addr.ip4, ip->gw.addr);
        snprintf(s_ping_target, sizeof(s_ping_target), IPSTR, IP2STR(&ip->gw));
    }
    target.type = IPADDR_TYPE_V4;

    esp_ping_config_t cfgp = ESP_PING_DEFAULT_CONFIG();
    cfgp.target_addr = target;
    cfgp.count       = ESP_PING_COUNT_INFINITE;
    cfgp.interval_ms = CONFIG_ZIGNODE_PING_INTERVAL_S * 1000;
    cfgp.timeout_ms  = 2000;
    cfgp.data_size   = 32;
    cfgp.interface   = esp_netif_get_netif_impl_index(netif);

    const esp_ping_callbacks_t cbs = { .on_ping_success = ping_ok, .on_ping_timeout = ping_timeout };
    s_ping_rtt = s_ping_sent = s_ping_lost = 0;
    if (esp_ping_new_session(&cfgp, &cbs, &s_ping) != ESP_OK) { s_ping = NULL; return; }
    if (esp_ping_start(s_ping) != ESP_OK) { esp_ping_delete_session(s_ping); s_ping = NULL; return; }
    ESP_LOGI(TAG, "pinging %s every %ds", s_ping_target, CONFIG_ZIGNODE_PING_INTERVAL_S);
}

static void ping_stop(void)
{
    if (!s_ping) return;
    esp_ping_stop(s_ping);
    esp_ping_delete_session(s_ping);
    s_ping = NULL;
}

void zn_wifi_link_stats(uint32_t *rtt_min, uint32_t *rtt_max, uint32_t *rtt_avg,
                        uint32_t *connects, uint32_t *drops, uint32_t *up_s)
{
    if (rtt_min)  *rtt_min  = (s_rtt_min == UINT32_MAX) ? 0 : s_rtt_min;
    if (rtt_max)  *rtt_max  = s_rtt_max;
    if (rtt_avg)  *rtt_avg  = s_rtt_n ? (s_rtt_sum / s_rtt_n) : 0;
    if (connects) *connects = s_connects;
    if (drops)    *drops    = s_drops;
    if (up_s)     *up_s     = s_up_since_us
                            ? (uint32_t)((esp_timer_get_time() - s_up_since_us) / 1000000) : 0;
}

void zn_wifi_ping_stats(uint32_t *rtt_ms, uint32_t *sent, uint32_t *lost,
                        char *target, size_t target_len)
{
    if (rtt_ms) *rtt_ms = s_ping_rtt;
    if (sent)   *sent   = s_ping_sent;
    if (lost)   *lost   = s_ping_lost;
    if (target && target_len) strlcpy(target, s_ping_target, target_len);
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
        if (s_state == ZN_WIFI_OFF) break;              /* we are the ones closing it */
        s_drops++;
        if (++s_tries <= MAX_ASSOC_TRIES) {
            ESP_LOGW(TAG, "disconnected, retry %d/%d", s_tries, MAX_ASSOC_TRIES);
            esp_wifi_connect();
        } else {
            ESP_LOGE(TAG, "could not associate — closing the window");
            s_state = ZN_WIFI_FAILED;
            zn_wifi_close();
        }
        break;
    default:
        break;
    }
}

/* Advertise zignode.local (+ _http._tcp) once we have an address, so the panel is reachable
 * by name whatever DHCP hands out — the fix for "which IP is it on today". Idempotent: mDNS
 * survives reconnects, so this runs a single time. */
static void mdns_start_once(void)
{
    static bool started = false;
    if (started) return;
    if (mdns_init() != ESP_OK) { ESP_LOGW(TAG, "mDNS init failed — reachable by IP only"); return; }
    mdns_hostname_set(CONFIG_ZIGNODE_MDNS_HOST);
    mdns_instance_name_set("ZigNode");
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    started = true;
    ESP_LOGW(TAG, "mDNS up: http://%s.local/", CONFIG_ZIGNODE_MDNS_HOST);
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
    s_ip4   = e->ip_info.ip.addr;
    s_tries = 0;
    s_state = ZN_WIFI_CONNECTED;
    s_connects++;
    s_up_since_us = esp_timer_get_time();

    mdns_start_once();
    ping_start(s_netif, &e->ip_info);

    /* The window is only worth opening if something answers on the other end — unless the
     * panel was deliberately switched off, in which case Wi-Fi is still up for ping and OTA
     * over Zigbee, just with nothing listening. */
    if (zn_web_autostart()) {
        esp_err_t err = zn_web_start();
        if (err != ESP_OK) ESP_LOGE(TAG, "web server failed to start: %s", esp_err_to_name(err));
    } else {
        ESP_LOGW(TAG, "web panel autostart is off — nothing listening on :80");
    }

    ESP_LOGW(TAG, "window open: http://" IPSTR "/ for %u more minute(s)",
             IP2STR(&e->ip_info.ip), (unsigned)zn_wifi_remaining_min());
}

#if !CONFIG_ZIGNODE_WIFI_ALWAYS_ON
static void close_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "maintenance window expired");
    zn_wifi_close();
}
#endif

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

#if CONFIG_ZIGNODE_WIFI_ALWAYS_ON
/* Bring Wi-Fi up only once Zigbee is actually on a network.
 *
 * Measured, not guessed: starting the station while the stack is still steering starves the
 * 802.15.4 scan and the join NEVER completes — "steering failed (ESP_FAIL)" forever, while
 * Wi-Fi associates happily 2 s in. Same failure the field reports in esp-zigbee-sdk#415.
 * Joining first costs a few seconds once; getting it wrong costs the Zigbee network entirely.
 *
 * The fallback matters as much: if there is no Zigbee network to join (coordinator down, not
 * paired yet), waiting forever would leave the device unreachable by BOTH radios. After
 * JOIN_GRACE_S we bring Wi-Fi up anyway, so the web UI is always a way back in. */
#define JOIN_GRACE_S    120
#define JOIN_POLL_US    (2 * 1000000ULL)

static esp_timer_handle_t s_join_waiter;
static int64_t            s_wait_started_us;

static void wait_join_cb(void *arg)
{
    (void)arg;
    const bool joined  = zn_zigbee_is_joined();
    const int64_t waited = esp_timer_get_time() - s_wait_started_us;

    if (!joined && waited < (int64_t)JOIN_GRACE_S * 1000000) return;   /* keep waiting */

    esp_timer_stop(s_join_waiter);
    if (joined) ESP_LOGW(TAG, "Zigbee joined after %llds — bringing Wi-Fi up permanently",
                         (long long)(waited / 1000000));
    else        ESP_LOGE(TAG, "no Zigbee network after %ds — bringing Wi-Fi up anyway so the "
                              "device stays reachable", JOIN_GRACE_S);
    zn_wifi_open(0xFFFF);
}
#endif

esp_err_t zn_wifi_init(void)
{
#if CONFIG_ZIGNODE_WIFI_ALWAYS_ON
    ESP_LOGW(TAG, "ALWAYS_ON: Wi-Fi will stay up once Zigbee has joined. Expect Zigbee to be "
                  "less reliable than radio-alone — run as an End Device, not a Router.");
    const esp_timer_create_args_t a = { .callback = wait_join_cb, .name = "wifi_join_wait" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&a, &s_join_waiter), TAG, "join waiter");
    s_wait_started_us = esp_timer_get_time();
    return esp_timer_start_periodic(s_join_waiter, JOIN_POLL_US);
#else
    ESP_LOGI(TAG, "ready; radio stays down until the maintenance window is opened");
    return ESP_OK;
#endif
}

esp_err_t zn_wifi_open(uint16_t minutes)
{
    if (minutes == 0) { zn_wifi_close(); return ESP_OK; }

    /* An update reboots the device, and a reboot with the pump latched on keeps watering
     * (docs/OTA.md). Refusing here means the window can never be the reason for that. */
    if (zn_pump_is_on()) {
        ESP_LOGW(TAG, "refused: the pump is running");
        s_state = ZN_WIFI_REFUSED;
        return ESP_ERR_INVALID_STATE;
    }

    char ssid[33], pass[65];
    if (!load_credentials(ssid, sizeof(ssid), pass, sizeof(pass))) {
        ESP_LOGE(TAG, "no SSID configured (NVS '%s' or CONFIG_ZIGNODE_WIFI_SSID)", NVS_KEY_SSID);
        s_state = ZN_WIFI_FAILED;
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(stack_up_once(), TAG, "wifi stack");

    wifi_config_t wc = { 0 };
    strlcpy((char *)wc.sta.ssid, ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, pass, sizeof(wc.sta.password));
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wc), TAG, "sta config");

    s_tries = 0;
    s_state = ZN_WIFI_CONNECTING;
    if (!s_running) {
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");
        s_running = true;
    } else {
        esp_wifi_connect();
    }

#if !CONFIG_ZIGNODE_WIFI_ALWAYS_ON
    if (minutes == ZN_WIFI_HOLD_OPEN) {
        /* Cancel any window already counting down — otherwise a hold requested part-way through one
         * would still be shut by the timer that window armed, which looks like the hold silently
         * failing. */
        if (s_close_timer) esp_timer_stop(s_close_timer);
        s_closes_at_us = 0;
        s_held         = true;
        ESP_LOGW(TAG, "connecting to '%s'; HELD OPEN until closed (not saved — reboots to windowed)",
                 ssid);
        return ESP_OK;
    }
    s_held = false;

    const uint16_t cap = CONFIG_ZIGNODE_WIFI_WINDOW_MAX_MIN;
    const uint16_t win = (minutes > cap) ? cap : minutes;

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

void zn_wifi_close(void)
{
    if (s_close_timer) esp_timer_stop(s_close_timer);
    s_closes_at_us = 0;
    s_held         = false;
    s_ip4 = 0;

    /* Keep the state if it explains WHY we are closing (refused / failed), so the diagnostic
     * attribute still says something useful after the radio is down. */
    if (s_state == ZN_WIFI_CONNECTING || s_state == ZN_WIFI_CONNECTED) s_state = ZN_WIFI_OFF;

    ping_stop();
    zn_web_stop();               /* nothing should be listening once the radio is down */

    if (s_running) {
        esp_wifi_disconnect();
        esp_wifi_stop();          /* stop, not deinit: reopening is then a fraction of a second */
        s_running = false;
        ESP_LOGW(TAG, "window closed — radio is back to Zigbee only");
    }
}

zn_wifi_state_t zn_wifi_state(void) { return s_state; }
uint32_t        zn_wifi_ip4(void)   { return s_ip4; }

uint16_t zn_wifi_remaining_min(void)
{
    if (s_closes_at_us == 0) return 0;
    int64_t left = s_closes_at_us - esp_timer_get_time();
    if (left <= 0) return 0;
    return (uint16_t)((left + 59999999) / 60000000);   /* round up, so "1" means "less than a minute" */
}

bool zn_wifi_held(void)
{
#if CONFIG_ZIGNODE_WIFI_ALWAYS_ON
    /* A build configured always-on is held by definition, and reporting otherwise would have the
     * display offer to "hold" something that is never going to close anyway. */
    return true;
#else
    return s_held;
#endif
}

#else  /* !CONFIG_ZIGNODE_ENABLE_WIFI ---------------------------------------------------- */

esp_err_t zn_wifi_init(void)
{
    ESP_LOGD(TAG, "not built in");
    return ESP_OK;
}
esp_err_t zn_wifi_open(uint16_t minutes) { (void)minutes; return ESP_ERR_NOT_SUPPORTED; }
void      zn_wifi_close(void) { }
zn_wifi_state_t zn_wifi_state(void) { return ZN_WIFI_DISABLED; }
uint32_t        zn_wifi_ip4(void) { return 0; }
uint16_t        zn_wifi_remaining_min(void) { return 0; }
bool            zn_wifi_held(void) { return false; }
void zn_wifi_link_stats(uint32_t *a, uint32_t *b, uint32_t *c,
                        uint32_t *d, uint32_t *e, uint32_t *f)
{
    if (a) *a = 0;
    if (b) *b = 0;
    if (c) *c = 0;
    if (d) *d = 0;
    if (e) *e = 0;
    if (f) *f = 0;
}
void zn_wifi_ping_stats(uint32_t *rtt_ms, uint32_t *sent, uint32_t *lost,
                        char *target, size_t target_len)
{
    if (rtt_ms) *rtt_ms = 0;
    if (sent)   *sent   = 0;
    if (lost)   *lost   = 0;
    if (target && target_len) target[0] = '\0';
}

#endif

/* ---- module descriptor (v2 registry): zn_wifi_init is a no-op stub on a board without Wi-Fi. ---- */
#include "zn_module.h"
const zn_module_t zn_mod_wifi = { .name = "wifi", .start = zn_wifi_init };
