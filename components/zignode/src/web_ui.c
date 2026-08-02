/*
 * web_ui.c — see web_ui.h. Only alive while the Wi-Fi maintenance window is open.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "web_ui.h"

#include "zn_internal.h"
#include "esp_log.h"

#if CONFIG_ZIGNODE_ENABLE_WIFI
static const char *TAG = "web";
#endif

#if CONFIG_ZIGNODE_ENABLE_WIFI

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>
#include <sys/time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"
#include "nvs.h"

#include "pump_control.h"
#include "watering_engine.h"
#include "watering_program.h"
#include "wifi_window.h"
#include "event_log.h"
#include "zignode.h"
#include "time_source.h"
#include "envpro.h"
#include "iaq.h"
#include "asr.h"
#include "board.h"
#include "sys_health.h"
#include "oled.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "zigbee_device.h"
#include "esp_wifi.h"

#define OTA_CHUNK 2048

static httpd_handle_t s_httpd;

#define NVS_NS        "plantpump"
#define NVS_KEY_AUTO  "web_auto"

bool zn_web_autostart(void)
{
    nvs_handle_t h;
    uint8_t v = 1;                      /* default ON */
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_AUTO, &v) != ESP_OK) v = 1;
        nvs_close(h);
    }
    return v != 0;
}

esp_err_t zn_web_set_autostart(bool on)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, NVS_KEY_AUTO, on ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGW(TAG, "autostart %s", on ? "enabled" : "disabled");
    return err;
}

/* Embedded by CMake from src/web/index.html, gzipped at build time. */
extern const uint8_t zn_page_start[] asm("_binary_index_html_gz_start");
extern const uint8_t zn_page_end[]   asm("_binary_index_html_gz_end");

/* ---- auth ------------------------------------------------------------------------------- */

static bool auth_ok(httpd_req_t *req)
{
    if (CONFIG_ZIGNODE_WEB_PASSWORD[0] == '\0') return true;     /* not configured */

    char hdr[128];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) return false;
    if (strncmp(hdr, "Basic ", 6) != 0) return false;

    unsigned char dec[128];
    size_t n = 0;
    if (mbedtls_base64_decode(dec, sizeof(dec) - 1, &n,
                              (const unsigned char *)hdr + 6, strlen(hdr) - 6) != 0) return false;
    dec[n] = '\0';

    const char *colon = strchr((char *)dec, ':');       /* user is ignored; the password is it */
    return colon && strcmp(colon + 1, CONFIG_ZIGNODE_WEB_PASSWORD) == 0;
}

static esp_err_t deny(httpd_req_t *req)
{
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"zignode\"");
    return httpd_resp_sendstr(req, "authentication required");
}

/* ---- handlers --------------------------------------------------------------------------- */

static esp_err_t h_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    /* The page only changes when the firmware does, so let a reload skip it entirely — one
     * fewer transfer competing with Zigbee every time someone opens the tab. */
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=600");
    return httpd_resp_send(req, (const char *)zn_page_start,
                           (ssize_t)(zn_page_end - zn_page_start));
}

static esp_err_t h_status(httpd_req_t *req)
{
    uint8_t age = 0xFF; zn_msrc_t src = ZN_MSRC_LOCAL_ADC;
    int moist = zn_we_effective_moisture(&age, &src);

    uint16_t pan = 0, shrt = 0xFFFF; uint8_t zch = 0; uint32_t poll_ms = 0;
    zn_zigbee_netinfo(&pan, &shrt, &zch, &poll_ms);

    zn_zb_link_t zl; zn_zigbee_linkinfo(&zl);

    wifi_ap_record_t ap = {0};
    const bool assoc = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
    const uint32_t ip = zn_wifi_ip4();

    esp_netif_ip_info_t ipi = {0};
    esp_netif_t *nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (nif) esp_netif_get_ip_info(nif, &ipi);

    uint32_t prtt = 0, psent = 0, plost = 0; char ptarget[16] = "";
    zn_wifi_ping_stats(&prtt, &psent, &plost, ptarget, sizeof(ptarget));
    uint32_t rmin = 0, rmax = 0, ravg = 0, conns = 0, drops = 0, upl = 0;
    zn_wifi_link_stats(&rmin, &rmax, &ravg, &conns, &drops, &upl);

    uint32_t zbsync = 0, ntsync = 0; int32_t toff = 0, utcoff = 0;
    zn_time_stats(&zbsync, &ntsync, &toff, &utcoff);

    char localbuf[24] = "";
    if (zn_time_source() != ZN_TIME_NONE) {
        time_t nowt = time(NULL);
        struct tm lt;
        localtime_r(&nowt, &lt);
        strftime(localbuf, sizeof(localbuf), "%Y-%m-%d %H:%M:%S", &lt);
    }

    const uint32_t run_s = zn_pump_total_run_s();

    int16_t tdc = 0; const bool have_t = zn_health_temp_dc(&tdc);
    uint32_t hp_total = 0, hp_free = 0, hp_min = 0, hp_big = 0;
    zn_health_heap(&hp_total, &hp_free, &hp_min, &hp_big);

    /* Running-image identity: the ELF SHA-256 pins the EXACT build that is executing, which a
     * version string cannot (two builds of "2.0.0" differ). 16 hex chars is plenty to compare
     * against `idf.py build` output or the hash printed by the OTA upload. */
    char elf_sha[17] = {0};
    esp_app_get_elf_sha256(elf_sha, sizeof(elf_sha));
    const esp_app_desc_t *appd = esp_app_get_description();

    /* Epoch milliseconds, so the panel can run a smooth clock between polls instead of showing a
     * value that only moves every few seconds. The browser interpolates from this + utc_offset. */
    struct timeval tvnow;
    gettimeofday(&tvnow, NULL);
    uint64_t epoch_ms = (uint64_t)tvnow.tv_sec * 1000ULL + (uint64_t)(tvnow.tv_usec / 1000);

    /* The NEGOTIATED PHY, not the AP's advertised capability. wifi_ap_record_t's phy_11ax bit only
     * says the access point can do 802.11ax; it does not say this link is running it. This call is
     * the one that answers "are we actually on Wi-Fi 6" — HE20 means yes. */
    static const char *PHYN[] = {"LR", "11b", "11g", "11a", "HT20", "HT40", "HE20", "VHT20"};
    wifi_phy_mode_t negphy = 0;
    const bool have_negphy = assoc && (esp_wifi_sta_get_negotiated_phymode(&negphy) == ESP_OK);
    const char *phy_str = have_negphy && (int)negphy < (int)(sizeof(PHYN) / sizeof(PHYN[0]))
                          ? PHYN[(int)negphy]
                          : (assoc ? (ap.phy_11ax ? "11ax?" : ap.phy_11n ? "11n" : "11g") : "-");

    /* STATIC, not on the stack. esp_http_server runs one task, and this handler cannot re-enter,
     * so a shared buffer is safe — whereas 4 KB of locals was not: the task gets 6 KB total (below),
     * and vsnprintf alone takes well over a kilobyte of it on RISC-V, on top of every getter's frame.
     *
     * It ran at 3072 and broke the moment the buffer grew with the climate/voice fields: the panel's
     * root still served fine while /api/status returned NOTHING — no error, no log, an empty body on
     * a healthy socket. Worth naming because a request that dies from stack exhaustion looks exactly
     * like a network problem, and that is where the hours go. */
    static char buf[4096];
    int n = snprintf(buf, sizeof(buf),
        "{\"version\":\"%s\",\"app_sha\":\"%s\",\"idf_ver\":\"%s\",\"epoch_ms\":%llu,"
        "\"pump\":%d,\"automation\":%d,\"engine\":%d,\"veto\":%d,"
        "\"moisture\":%d,\"moisture_age\":%u,\"moisture_src\":%d,"
        "\"pump_elapsed\":%u,\"pump_left\":%u,"
        "\"today_s\":%u,\"today_all_s\":%lu,\"runs\":%u,\"serial\":%lu,\"flags\":%u,"
        "\"total_run_s\":%lu,\"energy_wh\":%lu,\"uptime\":%lu,"
        "\"heap\":%lu,\"heap_min\":%lu,\"heap_total\":%lu,\"heap_largest\":%lu,"
        "\"cpu_pct\":%u,\"temp_dc\":%d,\"have_temp\":%d,"
        "\"reset_reason\":%d,\"events\":%u,"
        "\"zb_joined\":%d,\"zb_role\":\"%s\",\"zb_pan\":%u,\"zb_short\":%u,"
        "\"zb_channel\":%u,\"zb_poll_ms\":%lu,\"zb_ota_mfr\":%u,\"zb_ota_type\":%u,"
        "\"zb_ota_ver\":%lu,"
        "\"zb_parent_ok\":%d,\"zb_parent\":%u,\"zb_parent_lqi\":%u,\"zb_parent_rssi\":%d,"
        "\"zb_rssi\":%d,\"zb_lqi\":%u,"
        "\"zb_rtt\":%u,\"zb_rtt_min\":%u,\"zb_rtt_max\":%u,\"zb_rtt_avg\":%u,"
        "\"zb_coord_replies\":%lu,\"zb_coord_age\":%lu,"
        "\"wifi_state\":%d,\"wifi_ssid\":\"%s\",\"wifi_rssi\":%d,\"wifi_channel\":%u,"
        "\"wifi_bssid\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"wifi_phy\":\"%s\","
        "\"ip\":\"%u.%u.%u.%u\",\"gw\":\"" IPSTR "\",\"mask\":\"" IPSTR "\",\"mdns\":\"%s\","
        "\"wifi_up_s\":%lu,\"wifi_connects\":%lu,\"wifi_drops\":%lu,\"window_left\":%u,"
        "\"antenna_ext\":%d,\"web_autostart\":%d,\"oled\":%d,\"oled_flip\":%d,\"oled_auto\":%d,\"tz\":\"%s\","
        "\"ping_target\":\"%s\",\"ping_ms\":%lu,\"ping_min\":%lu,\"ping_max\":%lu,"
        "\"ping_avg\":%lu,\"ping_sent\":%lu,\"ping_lost\":%lu,"
        "\"time_src\":%d,\"time_age\":%lu,\"local_time\":\"%s\",\"utc_offset\":%ld,"
        "\"time_zb_syncs\":%lu,\"time_sntp_syncs\":%lu,\"time_offset\":%ld",
        zignode_version(), elf_sha, appd ? appd->idf_ver : "?", (unsigned long long)epoch_ms,
        zn_pump_is_on() ? 1 : 0, zn_we_is_enabled() ? 1 : 0,
        (int)zn_we_state(), (int)zn_we_last_veto(), moist, (unsigned)age, (int)src,
        (unsigned)zn_pump_elapsed_s(), (unsigned)zn_pump_remaining_s(),
        (unsigned)zn_we_today_run_s(), (unsigned long)zn_pump_today_all_s(), (unsigned)zn_we_today_runs(),
        (unsigned long)zn_wp_serial(), (unsigned)zn_pump_status_flags(),
        (unsigned long)run_s,
        (unsigned long)(((uint64_t)run_s * CONFIG_ZIGNODE_POWER_MW) / 3600000ULL),
        (unsigned long)(esp_timer_get_time() / 1000000),
        (unsigned long)hp_free, (unsigned long)hp_min,
        (unsigned long)hp_total, (unsigned long)hp_big,
        (unsigned)zn_health_cpu_pct(), (int)tdc, have_t ? 1 : 0,
        (int)esp_reset_reason(), (unsigned)zn_event_log_count(),
        zn_zigbee_is_joined() ? 1 : 0,
#if defined(CONFIG_ZB_ZED)
        "end device",
#else
        "router",
#endif
        (unsigned)pan, (unsigned)shrt, (unsigned)zch, (unsigned long)poll_ms,
        (unsigned)PUMP_MANUF_CODE, (unsigned)CONFIG_ZIGNODE_OTA_IMAGE_TYPE,
        (unsigned long)CONFIG_ZIGNODE_OTA_FILE_VERSION,
        zl.parent_found ? 1 : 0, (unsigned)zl.parent_short, (unsigned)zl.parent_lqi, (int)zl.parent_rssi,
        (int)zl.recent_rssi, (unsigned)zl.recent_lqi,
        (unsigned)zl.rtt_last_ms, (unsigned)zl.rtt_min_ms, (unsigned)zl.rtt_max_ms, (unsigned)zl.rtt_avg_ms,
        (unsigned long)zl.coord_replies, (unsigned long)zl.coord_last_age_s,
        (int)zn_wifi_state(), assoc ? (const char *)ap.ssid : "", assoc ? ap.rssi : 0,
        assoc ? ap.primary : 0,
        ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5],
        phy_str,
        (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
        (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF),
        IP2STR(&ipi.gw), IP2STR(&ipi.netmask), CONFIG_ZIGNODE_MDNS_HOST,
        (unsigned long)upl, (unsigned long)conns, (unsigned long)drops,
        (unsigned)zn_wifi_remaining_min(),
        zn_board_antenna_external() ? 1 : 0, zn_web_autostart() ? 1 : 0,
        zn_oled_present() ? 1 : 0, zn_oled_flipped() ? 1 : 0, zn_oled_autopage() ? 1 : 0,
        zn_time_tz(),
        ptarget, (unsigned long)prtt, (unsigned long)rmin, (unsigned long)rmax,
        (unsigned long)ravg, (unsigned long)psent, (unsigned long)plost,
        (int)zn_time_source(),
        (unsigned long)(zn_time_age_s() == UINT32_MAX ? 0 : zn_time_age_s()), localbuf,
        (long)utcoff, (unsigned long)zbsync, (unsigned long)ntsync, (long)toff);

    /* Climate + air quality, appended rather than threaded through the giant format above: the
     * block is optional (no sensor -> "env":0) and keeping it separate means the argument list of
     * the main snprintf does not grow another dozen positional entries to miscount. */
    if (n > 0 && n < (int)sizeof(buf)) {
        zn_env_t e;
        zn_iaq_t q;
        if (zn_env_read(&e)) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                ",\"env\":1,\"env_t\":%d,\"env_rh\":%lu,\"env_p\":%lu,\"gas_ohm\":%lu,"
                "\"gas_valid\":%d,\"env_age\":%u",
                (int)e.temp_c100, (unsigned long)e.rh_m1000, (unsigned long)e.press_pa,
                (unsigned long)e.gas_ohm, e.gas_valid ? 1 : 0, (unsigned)e.age_s);
        } else {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, ",\"env\":%d",
                          zn_env_present() ? 2 : 0);      /* 2 = present but still warming up */
        }
        /* iaq_age is the indices' OWN clock, not env_age: the block above disappears entirely when
         * the sensor stops answering, and even when it does answer its age_s belongs to the T/RH/P
         * sample, which keeps refreshing while a dead heater freezes everything below. */
        if (n > 0 && n < (int)sizeof(buf) && zn_iaq_get(&q)) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                ",\"iaq\":%u,\"iaq_pct\":%u,\"iaq_acc\":%d,\"eco2\":%u,\"bvoc\":%lu,"
                "\"iaq_base\":%lu,\"iaq_warmup\":%u,\"iaq_age\":%u",
                (unsigned)q.iaq, (unsigned)q.aq_pct, (int)q.accuracy, (unsigned)q.eco2_ppm,
                (unsigned long)q.bvoc_ppb, (unsigned long)q.base_ohm, (unsigned)q.warmup_s,
                (unsigned)q.age_s);
        }
    }
    /* Voice unit. Three states, not a boolean: the difference between "silent" and "noise but no
     * frames" is the whole diagnosis (a framing/baud fault versus nothing plugged in), and a
     * boolean would collapse it — which is what the OLED page was built to avoid, so the panel
     * must not undo it. */
    if (n > 0 && n < (int)sizeof(buf)) {
        zn_asr_t a;
        if (zn_asr_read(&a)) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                ",\"asr\":%d,\"asr_id\":%u,\"asr_text\":\"%s\",\"asr_age\":%lu,"
                "\"asr_count\":%lu,\"asr_stray\":%lu,\"asr_wake\":%u,\"asr_gated\":%d",
                zn_asr_present() ? 1 : 2, (unsigned)a.id, a.text ? a.text : "",
                (unsigned long)a.age_s, (unsigned long)a.count, (unsigned long)a.stray,
                (unsigned)zn_asr_wake_left_s(), zn_asr_wake_gated() ? 1 : 0);

            zn_asr_hist_t h[ZN_ASR_HIST];
            const int hn = zn_asr_history(h, ZN_ASR_HIST);
            if (hn > 0 && n > 0 && n < (int)sizeof(buf)) {
                n += snprintf(buf + n, sizeof(buf) - (size_t)n, ",\"asr_log\":[");
                for (int i = 0; i < hn && n > 0 && n < (int)sizeof(buf); i++)
                    n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                                  "%s{\"id\":%u,\"t\":\"%s\",\"age\":%lu}", i ? "," : "",
                                  (unsigned)h[i].id, h[i].text ? h[i].text : "",
                                  (unsigned long)h[i].age_s);
                if (n > 0 && n < (int)sizeof(buf)) n += snprintf(buf + n, sizeof(buf) - (size_t)n, "]");
            }
        } else {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n, ",\"asr\":0");
        }
    }
    if (n > 0 && n < (int)sizeof(buf))
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, ",\"wifi_held\":%d,\"rtc_battery\":%d}", zn_wifi_held() ? 1 : 0, (int)zn_rtc_state());

    /* snprintf returns what it WOULD have written. Sending that length would read past the
     * buffer, so clamp — a truncated status is a bug to notice, not a memory read to ship. */
    if (n < 0) return ESP_FAIL;
    if (n >= (int)sizeof(buf)) {
        ESP_LOGE(TAG, "status JSON truncated (%d >= %u) — enlarge the buffer", n, (unsigned)sizeof(buf));
        n = (int)sizeof(buf) - 1;
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

/* Tiny extractor for our own small JSON bodies. A parser would be more code than the thing
 * it parses, and every producer of these bodies is the page we serve. */
static int json_int(const char *body, const char *key, int fallback)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(body, pat);
    if (!p) return fallback;
    p = strchr(p, ':');
    if (!p) return fallback;
    p++;
    while (*p == ' ') p++;
    if (!strncmp(p, "true", 4))  return 1;
    if (!strncmp(p, "false", 5)) return 0;
    return atoi(p);
}

static int read_body(httpd_req_t *req, char *buf, size_t cap)
{
    int len = httpd_req_recv(req, buf, cap - 1);
    if (len <= 0) return -1;
    buf[len] = '\0';
    return len;
}

static esp_err_t h_auto(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[96];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");
    const bool on = json_int(body, "on", 0) != 0;
    zn_we_set_enabled(on);
    return httpd_resp_sendstr(req, on ? "automation on" : "automation off");
}

static esp_err_t h_run(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[96];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");
    const int rule = json_int(body, "rule", 255);
    esp_err_t err = zn_we_run_rule_now((uint8_t)rule);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, esp_err_to_name(err));
    }
    return httpd_resp_sendstr(req, rule == 255 ? "cycle aborted" : "rule started (gates still apply)");
}

static esp_err_t h_web(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[64];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");
    const bool on = json_int(body, "autostart", 1) != 0;
    zn_web_set_autostart(on);
    return httpd_resp_sendstr(req, on ? "panel will start with Wi-Fi"
                                      : "panel will NOT start with Wi-Fi (Zigbee can turn it back on)");
}

/* Hold the radio up, or hand it back its deadline. Reachable only over the very connection it keeps
 * alive, which is the point: closing the window from here is the last thing this session can do.
 *
 * `hold:0` restores a normal window rather than closing outright — a request that would drop the
 * connection replying to it is a footgun on a page whose only purpose is remote maintenance. Use the
 * existing window controls (or the wheel) to actually shut it down. */
static esp_err_t h_wifi(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[64];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");

    const bool hold = json_int(body, "hold", 1) != 0;
    const esp_err_t e = zn_wifi_open(hold ? ZN_WIFI_HOLD_OPEN
                                          : CONFIG_ZIGNODE_WIFI_WINDOW_MAX_MIN);
    if (e != ESP_OK)
        return httpd_resp_sendstr(req, zn_pump_is_on() ? "refused: the pump is running"
                                                       : "could not change the window");
    if (hold) return httpd_resp_sendstr(req, "Wi-Fi held open — not saved, reboots to windowed");
    char m[64];
    snprintf(m, sizeof(m), "window restored: %u min", (unsigned)CONFIG_ZIGNODE_WIFI_WINDOW_MAX_MIN);
    return httpd_resp_sendstr(req, m);
}

static esp_err_t h_antenna(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[64];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");
    const bool ext = json_int(body, "external", 0) != 0;
    esp_err_t e = zn_board_set_antenna(ext);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, esp_err_to_name(e));
    }
    return httpd_resp_sendstr(req, ext ? "external antenna (u.FL)" : "on-board ceramic antenna");
}

/* Pull a plain string value out of {"key":"value"}. Deliberately minimal — no escapes, no
 * nesting: the only string this panel ever posts is a POSIX TZ, which has none. */
static bool json_str(const char *body, const char *key, char *out, size_t out_len)
{
    char pat[24];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(body, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    p = strchr(p, '"');
    if (!p) return false;
    const char *end = strchr(++p, '"');
    if (!end) return false;
    size_t n = (size_t)(end - p);
    if (n == 0 || n >= out_len) return false;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

static esp_err_t h_tz(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[96];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");

    char tz[40];
    if (!json_str(body, "tz", tz, sizeof(tz)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "expected {\"tz\":\"<POSIX TZ>\"}");

    esp_err_t e = zn_time_set_tz(tz);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, esp_err_to_name(e));
    }
    /* Echo the resulting local time: a POSIX TZ has an INVERTED sign (Dubai/UTC+4 is "GST-4"),
     * so showing the clock is the fastest way to catch a sign slip. */
    char now[32] = "";
    if (zn_time_source() != ZN_TIME_NONE) {
        time_t t = time(NULL);
        struct tm lt;
        localtime_r(&t, &lt);
        strftime(now, sizeof(now), "%Y-%m-%d %H:%M:%S", &lt);
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "timezone %s%s%s", tz, now[0] ? " -> " : "", now);
    return httpd_resp_sendstr(req, msg);
}

static esp_err_t h_display(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[64];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");

    /* Same endpoint carries the carousel toggle: both are "how the display behaves", and one
     * request keeps the panel from having to know which knob lives where. */
    const int ap = json_int(body, "autopage", -1);
    if (ap >= 0) {
        esp_err_t ae = zn_oled_set_autopage(ap != 0);
        if (ae != ESP_OK) {
            httpd_resp_set_status(req, "409 Conflict");
            return httpd_resp_sendstr(req, "no display on this board");
        }
        return httpd_resp_sendstr(req, ap ? "auto-paging on" : "auto-paging off");
    }

    const bool flip = json_int(body, "flip", 0) != 0;
    esp_err_t e = zn_oled_set_flip(flip);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, e == ESP_ERR_NOT_SUPPORTED ? "no display on this board"
                                                                  : esp_err_to_name(e));
    }
    return httpd_resp_sendstr(req, flip ? "display rotated 180" : "display upright");
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    if (zn_pump_is_on()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "refused: the pump is running");
    }
    httpd_resp_sendstr(req, "rebooting");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return ESP_OK;
}

static esp_err_t h_rules(httpd_req_t *req)
{
    zn_wp_program_t pr;
    zn_wp_get(&pr);

    char buf[1600];
    int n = snprintf(buf, sizeof(buf),
        "{\"daily_budget_s\":%u,\"daily_max_runs\":%u,\"global_min_gap_min\":%u,"
        "\"moist_max_age_min\":%u,\"active_profile\":%u,\"automation\":%d,\"rules\":[",
        pr.daily_budget_s, pr.daily_max_runs, pr.global_min_gap_min,
        pr.moist_max_age_min, pr.active_profile, zn_we_is_enabled() ? 1 : 0);

    for (int i = 0; i < ZN_WP_MAX_RULES && n < (int)sizeof(buf) - 200; i++) {
        const zn_wp_rule_t *r = &pr.rule[i];
        n += snprintf(buf + n, sizeof(buf) - n,
            "%s{\"enabled\":%u,\"trigger\":%u,\"action\":%u,\"profiles\":%u,"
            "\"every_min\":%u,\"pulse_s\":%u,\"soak_s\":%u,\"max_pulses\":%u,"
            "\"moist_below\":%u,\"moist_stop\":%u,\"min_gap_min\":%u,"
            "\"tod_min\":%u,\"dow_mask\":%u,\"tod_catchup\":%u}",
            i ? "," : "", r->enabled, r->trigger, r->action, r->profile_mask,
            r->every_min, r->pulse_s, r->soak_s, r->max_pulses,
            r->moist_below_pct, r->moist_stop_pct, r->min_gap_min,
            r->tod_min, r->dow_mask, r->tod_catchup_min);
    }
    n += snprintf(buf + n, sizeof(buf) - n, "]}");

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t h_rule_put(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);
    char body[512];
    if (read_body(req, body, sizeof(body)) < 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");

    const int idx = json_int(body, "index", -1);
    if (idx < 0 || idx >= ZN_WP_MAX_RULES) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "index must be 0..7");
    }

    /* Start from what is stored so a partial body edits rather than blanks the rule. */
    zn_wp_rule_t r;
    if (zn_wp_rule_get((uint8_t)idx, &r) != ESP_OK) memset(&r, 0, sizeof(r));

    r.enabled         = (uint8_t)json_int(body, "enabled",      r.enabled);
    r.trigger         = (uint8_t)json_int(body, "trigger",      r.trigger);
    r.action          = (uint8_t)json_int(body, "action",       r.action);
    r.profile_mask    = (uint8_t)json_int(body, "profiles",     r.profile_mask);
    r.every_min       = (uint16_t)json_int(body, "every_min",   r.every_min);
    r.pulse_s         = (uint16_t)json_int(body, "pulse_s",     r.pulse_s);
    r.soak_s          = (uint16_t)json_int(body, "soak_s",      r.soak_s);
    r.max_pulses      = (uint8_t)json_int(body, "max_pulses",   r.max_pulses);
    r.moist_below_pct = (uint8_t)json_int(body, "moist_below",  r.moist_below_pct);
    r.moist_stop_pct  = (uint8_t)json_int(body, "moist_stop",   r.moist_stop_pct);
    r.min_gap_min     = (uint16_t)json_int(body, "min_gap_min", r.min_gap_min);
    r.tod_min         = (uint16_t)json_int(body, "tod_min",     r.tod_min);
    r.dow_mask        = (uint8_t)json_int(body, "dow_mask",     r.dow_mask);
    r.tod_catchup_min = (uint8_t)json_int(body, "tod_catchup",  r.tod_catchup_min);

    /* The device validates; the page does not get to store something the engine would choke
     * on. Same authority as the Zigbee rule editor. */
    zn_wp_err_t v = zn_wp_validate_rule(&r);
    if (v != ZN_WP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, zn_wp_err_str(v));
    }
    if (zn_wp_rule_put((uint8_t)idx, &r) != ESP_OK) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "rejected");
    }
    return httpd_resp_sendstr(req, "rule saved");
}

static esp_err_t h_log(httpd_req_t *req)
{
    const uint16_t total = zn_event_log_count();
    const uint16_t show  = (total > 40) ? 40 : total;      /* newest 40 — the page is a view */

    char buf[2600];
    int n = snprintf(buf, sizeof(buf), "{\"count\":%u,\"events\":[", total);
    for (uint16_t k = 0; k < show && n < (int)sizeof(buf) - 120; k++) {
        const uint16_t i = (uint16_t)(total - show + k);
        event_rec_t e;
        if (!zn_event_log_get(i, &e)) continue;
        n += snprintf(buf + n, sizeof(buf) - n,
            "%s{\"i\":%u,\"uptime\":%lu,\"type\":%u,\"boot\":%u,\"arg\":%u}",
            k ? "," : "", i, (unsigned long)e.uptime_s, e.type, e.boot, e.arg);
    }
    n += snprintf(buf + n, sizeof(buf) - n, "]}");

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

/* Turn a refused pump start into a sentence a person can read, instead of the raw
 * "ESP_ERR_INVALID_STATE". The reason is whichever gate the refusal just flagged. A manual dose
 * bypasses the min-off cooldown, so in practice only the firmware lock or dry-run protection can
 * still refuse it — and now they say so. */
static const char *pump_reason(esp_err_t e)
{
    uint8_t f = zn_pump_status_flags();
    if (f & PUMP_FLAG_INHIBITED)    return "locked for a firmware update — try again once it finishes";
    if (f & PUMP_FLAG_DRYRUN_BLOCK) return "dry-run protection: no water available (check the sensor)";
    if (f & PUMP_FLAG_COOLDOWN)     return "cooling down between automatic runs — one moment";
    return esp_err_to_name(e);
}

static esp_err_t h_pump(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);

    char body[64];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty body");
    body[len] = '\0';

    /* {"for":N} runs for N seconds and stops itself. Not sugar for on-then-off: it goes
     * through zn_pump_run_for(), so the stop is armed on the DEVICE and still happens if the
     * browser closes, the Wi-Fi drops or the page never sends the off. */
    const int secs = json_int(body, "for", 0);
    if (secs > 0) {
        /* Whether this STARTS or EXTENDS has to be sampled before the call, and it is the more
         * useful half of the answer: pressing the dose button twice is a normal way to ask for more
         * water, and "running for 5s" both times gives no way to tell an added dose from a click
         * that did nothing. */
        const bool extending = zn_pump_is_on();

        esp_err_t e = zn_pump_run_for((uint16_t)secs, true);   /* manual dose: no cooldown gate */
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "manual dose refused: %s", esp_err_to_name(e));
            httpd_resp_set_status(req, "409 Conflict");
            return httpd_resp_sendstr(req, pump_reason(e));
        }
        /* Report the resulting REMAINING time rather than what was asked for. They differ whenever
         * the max-runtime cap clamps the extension, and that is exactly the moment somebody needs
         * to be told — otherwise a request the device silently trimmed reads as one it honoured. */
        char msg[64];
        const uint16_t left = zn_pump_remaining_s();
        if (extending) snprintf(msg, sizeof(msg), "+%ds — %us left", secs, (unsigned)left);
        else           snprintf(msg, sizeof(msg), "watering %ds", secs);
        return httpd_resp_sendstr(req, msg);
    }

    /* Small enough that a JSON parser would cost more than it explains. */
    const bool on = strstr(body, "true") != NULL || strstr(body, ":1") != NULL;
    esp_err_t err = zn_pump_set(on);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "pump %s refused: %s", on ? "ON" : "OFF", esp_err_to_name(err));
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, esp_err_to_name(err));
    }
    return httpd_resp_sendstr(req, on ? "on" : "off");
}

static esp_err_t h_ota(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);

    /* STOP the pump rather than refuse. The reason the old refusal existed still holds — the update
     * lands via a reboot, and a reboot with the pump latched on keeps watering (docs/OTA.md) — but
     * refusing was the wrong conclusion from it: it means a device whose pump is stuck ON cannot be
     * updated, which is exactly the situation where the update is most likely to be the fix. The
     * cost of stopping is an interrupted watering cycle; the cost of refusing can be a flooded pot
     * and no way to intervene remotely.
     *
     * Ordering matters: OFF happens BEFORE a single byte of the image is accepted, so the pump is
     * already down no matter where the transfer then fails. */
    if (zn_pump_is_on()) {
        if (zn_pump_set(false) != ESP_OK) {
            /* It would not stop. Rebooting now is the one action guaranteed to make that worse, so
             * this is the case that still refuses — and it is a fault worth naming, not a policy. */
            ESP_LOGE(TAG, "OTA refused: the pump is running and will not stop");
            zn_event_log_add(EVT_OTA, ZN_OTA_EVT_REFUSED);
            httpd_resp_set_status(req, "409 Conflict");
            return httpd_resp_sendstr(req, "refused: the pump is running and would not stop");
        }
        ESP_LOGW(TAG, "OTA: pump forced OFF before accepting the image");
        zn_event_log_add(EVT_PUMP_OFF, 0);
    }
    /* Hold it down for the rest of the update. Without this the watering engine, a rule coming due,
     * or a Zigbee command could start it again mid-transfer — and the reboot at the end would land
     * with the pump on after all, which is the very outcome the stop above was for. */
    zn_pump_inhibit(true, "web ota");
    if (req->content_len <= 0) {
        zn_pump_inhibit(false, "web ota");
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no image");
    }

    /* ---- end-to-end integrity ---------------------------------------------------------------
     * esp_ota_end() validates the ESP-IDF image structure and its appended SHA-256, so a plainly
     * CORRUPT image is already rejected. What that cannot catch is "a valid image, but not the
     * one you meant to send" — a truncated upload that still parses, a stale binary, or a
     * substituted one (the panel's auth is optional, and anyone on the LAN can reach it).
     * So we hash every byte we accept and, when the client declares the digest up front via
     * X-SHA-256, refuse to commit anything that does not match. Wi-Fi shares a single radio
     * with 802.15.4 on this hardware, which makes a megabyte-long upload precisely where a
     * silent truncation would show up. */
    char want[80] = {0};
    const bool have_want =
        httpd_req_get_hdr_value_str(req, "X-SHA-256", want, sizeof(want)) == ESP_OK;
    if (have_want) {
        for (char *p = want; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (strlen(want) != 64) {
            zn_pump_inhibit(false, "web ota");
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                       "X-SHA-256 must be 64 hex characters");
        }
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        zn_pump_inhibit(false, "web ota");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no OTA slot");
    }

    esp_ota_handle_t h = 0;
    esp_err_t err = esp_ota_begin(part, req->content_len, &h);
    if (err != ESP_OK) {
        zn_pump_inhibit(false, "web ota");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota_begin");
    }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);        /* 0 = SHA-256 (not SHA-224) */

    /* Already inhibited above, before any byte was accepted — see the top of this handler. */
    zn_event_log_add(EVT_OTA, ZN_OTA_EVT_START);
    ESP_LOGW(TAG, "OTA upload -> %s, %d bytes (pump locked)%s", part->label, req->content_len,
             have_want ? ", digest declared" : "");

    static char chunk[OTA_CHUNK];          /* static: 2 KB does not belong on the httpd stack */
    int left = req->content_len;
    while (left > 0) {
        int got = httpd_req_recv(req, chunk, (left < OTA_CHUNK) ? left : OTA_CHUNK);
        if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (got <= 0) { err = ESP_FAIL; break; }
        mbedtls_sha256_update(&sha, (const unsigned char *)chunk, (size_t)got);
        err = esp_ota_write(h, chunk, got);
        if (err != ESP_OK) break;
        left -= got;
    }

    unsigned char digest[32];
    char got_hex[65] = {0};
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    for (int i = 0; i < 32; i++) snprintf(got_hex + i * 2, 3, "%02x", digest[i]);

    /* Gate BEFORE esp_ota_end()/set_boot_partition, so a mismatch never becomes bootable. */
    if (err == ESP_OK && have_want && strcmp(got_hex, want) != 0) {
        ESP_LOGE(TAG, "OTA integrity FAILED — got %s, declared %s", got_hex, want);
        esp_ota_abort(h);
        zn_event_log_add(EVT_OTA, ZN_OTA_EVT_ABORTED);
        zn_pump_inhibit(false, "web ota");
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req,
            "integrity check failed — digest mismatch, nothing was committed");
    }
    ESP_LOGW(TAG, "OTA upload sha256 %s%s", got_hex, have_want ? " (declared digest matches)" : "");

    if (err == ESP_OK) err = esp_ota_end(h);
    else               esp_ota_abort(h);
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(err));
        zn_event_log_add(EVT_OTA, ZN_OTA_EVT_ABORTED);
        zn_pump_inhibit(false, "web ota");
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, esp_err_to_name(err));
    }

    zn_event_log_add(EVT_OTA, ZN_OTA_EVT_APPLYING);
    {   /* echo the digest we actually stored: it is how you confirm, after the reboot, that the
         * running image is the file you built (compare with the app_sha in /api/status). */
        char ok[160];
        snprintf(ok, sizeof(ok),
                 "written, sha256 %.16s%s — rebooting; the image must pass the health gate "
                 "or it will be rolled back", got_hex, have_want ? " (verified)" : "");
        httpd_resp_sendstr(req, ok);
    }
    zn_pump_set(false);                    /* belt and braces before the reboot */
    ESP_LOGW(TAG, "OTA written — rebooting into %s", part->label);
    vTaskDelay(pdMS_TO_TICKS(400));        /* let the response actually leave */
    esp_restart();
    return ESP_OK;
}

/* ---- lifecycle -------------------------------------------------------------------------- */

esp_err_t zn_web_start(void)
{
    if (s_httpd) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable  = true;
    /* A browser opens several connections at once and the page polls; the stock 7 sockets run
     * out and the device looks dead to the very tool you opened to find out why. The page no
     * longer polls on a fixed interval either — see web_page.h. */
    cfg.max_open_sockets  = 7;    /* must leave lwip room for SNTP, ping and the listener */
    cfg.linger_timeout    = 2;
    cfg.max_uri_handlers = 14;
    cfg.stack_size       = 8192;           /* OTA does flash work; the JSON builders use
                                            * vsnprintf, which is over a kilobyte by itself */
    cfg.recv_wait_timeout = 15;            /* a 1 MB upload over a shared radio is not instant */
    cfg.send_wait_timeout = 15;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) { s_httpd = NULL; return err; }

    static const httpd_uri_t uris[] = {
        {.uri = "/",            .method = HTTP_GET,  .handler = h_root},
        {.uri = "/api/status",  .method = HTTP_GET,  .handler = h_status},
        {.uri = "/api/pump",    .method = HTTP_POST, .handler = h_pump},
        {.uri = "/api/ota",     .method = HTTP_POST, .handler = h_ota},
        {.uri = "/api/auto",    .method = HTTP_POST, .handler = h_auto},
        {.uri = "/api/run",     .method = HTTP_POST, .handler = h_run},
        {.uri = "/api/reboot",  .method = HTTP_POST, .handler = h_reboot},
        {.uri = "/api/antenna", .method = HTTP_POST, .handler = h_antenna},
        {.uri = "/api/display", .method = HTTP_POST, .handler = h_display},
        {.uri = "/api/tz",      .method = HTTP_POST, .handler = h_tz},
        {.uri = "/api/web",     .method = HTTP_POST, .handler = h_web},
        {.uri = "/api/wifi",    .method = HTTP_POST, .handler = h_wifi},
        {.uri = "/api/rules",   .method = HTTP_GET,  .handler = h_rules},
        {.uri = "/api/rule",    .method = HTTP_POST, .handler = h_rule_put},
        {.uri = "/api/log",     .method = HTTP_GET,  .handler = h_log},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(s_httpd, &uris[i]);

    ESP_LOGW(TAG, "listening on :80 (%s)", CONFIG_ZIGNODE_WEB_PASSWORD[0]
                                            ? "password required for pump/OTA"
                                            : "NO password — set CONFIG_ZIGNODE_WEB_PASSWORD");
    return ESP_OK;
}

void zn_web_stop(void)
{
    if (!s_httpd) return;
    httpd_stop(s_httpd);
    s_httpd = NULL;
    ESP_LOGI(TAG, "stopped");
}

bool zn_web_running(void) { return s_httpd != NULL; }

#else  /* !CONFIG_ZIGNODE_ENABLE_WIFI */

esp_err_t zn_web_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void      zn_web_stop(void) { }
bool      zn_web_running(void) { return false; }
bool      zn_web_autostart(void) { return false; }
esp_err_t zn_web_set_autostart(bool on) { (void)on; return ESP_ERR_NOT_SUPPORTED; }

#endif
