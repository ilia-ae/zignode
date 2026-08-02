/*
 * time_source.c — see time_source.h for why there are two providers and which one wins.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "time_source.h"
#include "nvs.h"

#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "zn_internal.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"

#if CONFIG_ZIGNODE_ENABLE_WIFI
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "wifi_window.h"
#endif

static const char *TAG = "time";

/* Zigbee counts from 2000-01-01; Unix from 1970-01-01. */
#define ZB_EPOCH_OFFSET  946684800UL

/* How long an SNTP sync is considered fresher than anything Zigbee could offer. Beyond this
 * we take whatever arrives — a slightly jittery clock beats a stale one. */
#define SNTP_PREFERRED_S (6 * 3600)

static volatile zn_time_src_t s_src;
static volatile int64_t       s_synced_at_us;
static esp_timer_handle_t     s_poll;
static volatile uint32_t      s_syncs[4];        /* indexed by zn_time_src_t */
static volatile int32_t       s_last_offset_s;

static void adopt(time_t unix_s, zn_time_src_t src)
{
    /* Sanity: anything before 2024 is a provider that does not actually know the time. Taking
     * it would make every schedule fire at once. */
    if (unix_s < 1704067200L) {
        ESP_LOGW(TAG, "ignoring implausible time %lld from source %d", (long long)unix_s, (int)src);
        return;
    }
    /* The RTC is the fallback of last resort: it seeds a cold boot, but never overrides a clock
     * we already have from the network. */
    if (src == ZN_TIME_RTC && s_src != ZN_TIME_NONE) return;
    if (src == ZN_TIME_ZIGBEE && s_src == ZN_TIME_SNTP && zn_time_age_s() < SNTP_PREFERRED_S) {
        return;                                   /* SNTP is fresh; leave it alone */
    }

    /* Record how far off we were BEFORE adopting: that difference is the only measurement we
     * have of whether the sources agree, and of how badly the clock drifts between syncs. */
    if (s_src != ZN_TIME_NONE) s_last_offset_s = (int32_t)(unix_s - time(NULL));
    if (src < 4) s_syncs[src]++;

    struct timeval tv = { .tv_sec = unix_s, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    s_src          = src;
    s_synced_at_us = esp_timer_get_time();

    char buf[32];
    struct tm tm_local;
    localtime_r(&unix_s, &tm_local);
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_local);
    static const char *const SRC[] = { "none", "Zigbee", "SNTP", "RTC" };
    ESP_LOGW(TAG, "clock set from %s: %s (local)", SRC[src < 4 ? (int)src : 0], buf);

    /* Push a network-quality time down to the battery-backed RTC so the next cold boot starts
     * close to correct. Not for an RTC-sourced adopt (that came FROM the RTC). */
    if (src == ZN_TIME_SNTP || src == ZN_TIME_ZIGBEE) zn_rtc_write((uint32_t)unix_s);
}

static volatile bool s_zb_reply_seen;   /* the coordinator has answered a Time read at least once */

void zn_time_from_zigbee(uint32_t zb_utc)
{
    /* Record the reply BEFORE adopt(): on the C6 adopt() drops the value while SNTP is fresh, but
     * the fact that the coordinator answered at all is what the fast-probe below waits for. */
    s_zb_reply_seen = true;
    adopt((time_t)zb_utc + ZB_EPOCH_OFFSET, ZN_TIME_ZIGBEE);
}

void zn_time_from_rtc(uint32_t unix_s)
{
    adopt((time_t)unix_s, ZN_TIME_RTC);
}

/* Weak default: no RTC in this build. rtc.c provides the strong version when built. */
__attribute__((weak)) void zn_rtc_write(uint32_t unix_s) { (void)unix_s; }
/* Weak too: a board with no PCF8563 reports ABSENT rather than failing to link, which keeps the
 * attribute present on every board and lets one Z2M converter serve them all. */
__attribute__((weak)) zn_rtc_state_t zn_rtc_state(void) { return ZN_RTC_ABSENT; }

#if CONFIG_ZIGNODE_ENABLE_WIFI
static void on_sntp(struct timeval *tv)
{
    adopt(tv->tv_sec, ZN_TIME_SNTP);
}
#endif

/* Re-ask periodically: SNTP keeps itself honest, but the Zigbee path is a poll, and a device
 * that syncs once at boot drifts for as long as it stays up.
 *
 * Self-re-arming, not periodic, so the cadence can adapt: a single Time read at boot is not
 * enough, because Wi-Fi/Zigbee coexistence frequently drops the coordinator's reply (which is
 * why the panel could sit on "coordinator: never" for an hour). Probe every ~15 s until the
 * coordinator answers once — or a cap is hit so a truly deaf link does not poll forever — then
 * settle to the configured interval. */
#define TIME_FAST_PROBE_US   (15ULL * 1000000ULL)
#define TIME_FAST_PROBE_MAX  20            /* ~5 min of fast probing, then back off regardless */

static void poll_cb(void *arg)
{
    (void)arg;
    static uint32_t fast_tries;
    zn_time_request_zigbee();

    uint64_t slow_us = (uint64_t)CONFIG_ZIGNODE_TIME_POLL_MIN * 60ULL * 1000000ULL;
    uint64_t next_us;
    if (s_zb_reply_seen || fast_tries >= TIME_FAST_PROBE_MAX) {
        next_us = slow_us;
    } else {
        fast_tries++;
        next_us = TIME_FAST_PROBE_US;
    }
    esp_timer_start_once(s_poll, next_us);
}

/* ---- timezone ---------------------------------------------------------------------------
 * A POSIX TZ string rather than a fixed offset, because an offset cannot express daylight
 * saving: "+1 hour" is wrong for half the year anywhere that observes it, and a watering rule
 * written as 06:00 would drift by an hour twice a year. tzset() applies the DST rules for us. */

#define TZ_NVS_NS   "plantpump"
#define TZ_NVS_KEY  "tz"

static char s_tz[40];

static void tz_apply(const char *tz)
{
    setenv("TZ", tz, 1);
    tzset();
    snprintf(s_tz, sizeof(s_tz), "%s", tz);
}

const char *zn_time_tz(void) { return s_tz; }

esp_err_t zn_time_set_tz(const char *tz)
{
    if (!tz || !*tz || strlen(tz) >= sizeof(s_tz)) return ESP_ERR_INVALID_ARG;

    tz_apply(tz);

    nvs_handle_t h;
    esp_err_t err = nvs_open(TZ_NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_str(h, TZ_NVS_KEY, tz);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    /* Log the resulting wall clock, not just the string: a POSIX TZ has an INVERTED sign
     * (Dubai/UTC+4 is "GST-4"), so seeing the time makes a sign slip obvious immediately. */
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    ESP_LOGW(TAG, "timezone set to '%s' -> local %02d:%02d", tz, lt.tm_hour, lt.tm_min);
    return err;
}

/* Called from the init prologue, well before the time MODULE starts: the RTC (CORE band) seeds
 * the clock before the time module (RADIO band) would run, so the zone must already be set or
 * that first reading is interpreted — and logged as "local" — in the wrong one.
 * Rules are written in LOCAL minutes past midnight, so a wrong zone means a "06:00" rule fires
 * at the right number on the wrong morning. Kconfig supplies the default; a value set at runtime
 * lives in NVS and overrides it, so a rebuild never silently moves the clock. */
void zn_time_init_tz(void)
{
    char tz[sizeof(s_tz)];
    size_t len = sizeof(tz);
    nvs_handle_t nh;
    bool from_nvs = false;
    if (nvs_open(TZ_NVS_NS, NVS_READONLY, &nh) == ESP_OK) {
        from_nvs = (nvs_get_str(nh, TZ_NVS_KEY, tz, &len) == ESP_OK);
        nvs_close(nh);
    }
    tz_apply(from_nvs ? tz : CONFIG_ZIGNODE_TZ);
    ESP_LOGI(TAG, "timezone %s (%s)", s_tz, from_nvs ? "from NVS" : "build default");
}

esp_err_t zn_time_init(void)
{
    if (!s_tz[0]) zn_time_init_tz();       /* belt and braces if the prologue ever skips it */

#if CONFIG_ZIGNODE_ENABLE_WIFI
    /* SNTP registers an IP event handler, so the netif layer and the default event loop have
     * to exist FIRST. They normally do not yet: Wi-Fi is brought up after this, deliberately,
     * so that Zigbee joins on a quiet radio. Both calls are safe to repeat — the Wi-Fi module
     * makes the same ones and tolerates ESP_ERR_INVALID_STATE. Without this, SNTP fails at
     * init with "Failed to register IP event" and the device silently has only one clock. */
    esp_netif_init();
    esp_event_loop_create_default();

    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_ZIGNODE_SNTP_SERVER);
    cfg.start                 = true;
    cfg.server_from_dhcp      = true;     /* the router usually is the best NTP server here */
    cfg.renew_servers_after_new_IP = true;
    cfg.sync_cb               = on_sntp;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "SNTP init failed: %s (Zigbee time still available)", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "SNTP armed (server '%s' + DHCP-provided)", CONFIG_ZIGNODE_SNTP_SERVER);
    }
#endif

    const esp_timer_create_args_t a = { .callback = poll_cb, .name = "time_poll" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&a, &s_poll), TAG, "poll timer");
    /* First probe soon after boot (not a full interval later); poll_cb re-arms itself and does
     * the fast/slow adaptation from there. */
    ESP_RETURN_ON_ERROR(esp_timer_start_once(s_poll, 8ULL * 1000000ULL), TAG, "poll start");

    ESP_LOGI(TAG, "TZ=%s, probing the coordinator until it answers, then every %d min",
             CONFIG_ZIGNODE_TZ, CONFIG_ZIGNODE_TIME_POLL_MIN);
    return ESP_OK;
}

bool zn_time_of_day(uint16_t *minutes_past_midnight, uint8_t *dow_bit)
{
    if (s_src == ZN_TIME_NONE) return false;

    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year < 124) return false;            /* clock lost (year < 2024) */

    if (minutes_past_midnight) *minutes_past_midnight = (uint16_t)(t.tm_hour * 60 + t.tm_min);
    if (dow_bit) {
        /* tm_wday is 0=Sunday; the rule mask is bit0=Monday. */
        const int mon0 = (t.tm_wday + 6) % 7;
        *dow_bit = (uint8_t)(1u << mon0);
    }
    return true;
}

zn_time_src_t zn_time_source(void) { return s_src; }

void zn_time_stats(uint32_t *zb_syncs, uint32_t *sntp_syncs,
                   int32_t *last_offset_s, int32_t *utc_offset_s)
{
    if (zb_syncs)      *zb_syncs      = s_syncs[ZN_TIME_ZIGBEE];
    if (sntp_syncs)    *sntp_syncs    = s_syncs[ZN_TIME_SNTP];
    if (last_offset_s) *last_offset_s = s_last_offset_s;
    if (utc_offset_s) {
        /* newlib here has no tm_gmtoff. The obvious workaround — mktime() on the UTC breakdown
         * — needs an tm_isdst, and forcing 0 makes libc assume STANDARD time, so the answer is
         * an hour short exactly while daylight saving is active. Compare the two breakdowns
         * directly instead: no guessing, correct in every zone. */
        time_t now = time(NULL);
        struct tm lt, gt;
        localtime_r(&now, &lt);
        gmtime_r(&now, &gt);

        int32_t off = (int32_t)((lt.tm_hour - gt.tm_hour) * 3600
                              + (lt.tm_min  - gt.tm_min)  * 60
                              + (lt.tm_sec  - gt.tm_sec));
        /* The two can land on different days; year-end is the case people forget. */
        int dday = lt.tm_yday - gt.tm_yday;
        if (lt.tm_year != gt.tm_year) dday = (lt.tm_year > gt.tm_year) ? 1 : -1;
        if      (dday ==  1) off += 86400;
        else if (dday == -1) off -= 86400;
        *utc_offset_s = off;
    }
}

uint32_t zn_time_age_s(void)
{
    if (!s_synced_at_us) return UINT32_MAX;
    return (uint32_t)((esp_timer_get_time() - s_synced_at_us) / 1000000);
}

/* ---- module descriptor (v2 registry): radio-phase (needs the stack/Wi-Fi up). ---- */
#include "zn_module.h"
const zn_module_t zn_mod_time = { .name = "time", .start = zn_time_init };
