/*
 * oled.c — SSD1306 128x64 status display (Seeed XIAO Expansion Base) over the shared I2C bus.
 *
 * A small clean-room driver (init sequence + a 1 KB framebuffer flushed page-addressed) plus a
 * public-domain 5x7 font, and a status screen: pump state + live run timer, soil moisture, the
 * Zigbee link, Wi-Fi/IP, and the mDNS name to reach the panel. Repaints on every broadcast event
 * and on a 1 s timer (for the running-pump clock). Rendering pulls the same getters the web panel
 * does; it never blocks the event path (the flush runs from the timer / a short on_event).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_internal.h"
#include "board_pins.h"        /* BOARD_HAS_OLED must be visible BEFORE the gate below */

#if CONFIG_ZIGNODE_ENABLE_OLED && defined(BOARD_HAS_OLED)

#include "board.h"
#include "i2c_bus.h"
#include "pump_control.h"
#include "watering_engine.h"
#include "zigbee_device.h"
#include "oled.h"
#include "sys_health.h"
#include "time_source.h"
#include "event_log.h"
#include "nvs.h"

#define OLED_NVS_NS           "plantpump"   /* shared app namespace — see nvs_store.c on the name */
#define OLED_NVS_KEY_FLIP     "oled_flip"
#define OLED_NVS_KEY_AUTOPAGE "oled_auto"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include <sys/time.h>
#if CONFIG_ZIGNODE_ENABLE_WIFI
#include "wifi_window.h"
#endif

static const char *TAG = "oled";

#define W 128
#define H 64
#define PAGES (H / 8)

static i2c_master_dev_handle_t s_dev;
static esp_timer_handle_t      s_tick;
static uint8_t                 s_fb[W * PAGES];   /* 1 bit/pixel, page-major */

/* 5x7 font, ASCII 0x20..0x7F. Each glyph is 5 columns; bit0=top row. Public domain. */
static const uint8_t FONT[96][5] = {
{0,0,0,0,0},{0,0,0x5F,0,0},{0,7,0,7,0},{0x14,0x7F,0x14,0x7F,0x14},{0x24,0x2A,0x7F,0x2A,0x12},
{0x23,0x13,8,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0,5,3,0,0},{0,0x1C,0x22,0x41,0},
{0,0x41,0x22,0x1C,0},{0x14,8,0x3E,8,0x14},{8,8,0x3E,8,8},{0,0x50,0x30,0,0},{8,8,8,8,8},
{0,0x60,0x60,0,0},{0x20,0x10,8,4,2},{0x3E,0x51,0x49,0x45,0x3E},{0,0x42,0x7F,0x40,0},
{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},{0x18,0x14,0x12,0x7F,0x10},
{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{1,0x71,9,5,3},{0x36,0x49,0x49,0x49,0x36},
{6,0x49,0x49,0x29,0x1E},{0,0x36,0x36,0,0},{0,0x56,0x36,0,0},{8,0x14,0x22,0x41,0},
{0x14,0x14,0x14,0x14,0x14},{0,0x41,0x22,0x14,8},{2,1,0x51,9,6},{0x32,0x49,0x79,0x41,0x3E},
{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
{0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,9,9,9,1},{0x3E,0x41,0x49,0x49,0x7A},
{0x7F,8,8,8,0x7F},{0,0x41,0x7F,0x41,0},{0x20,0x40,0x41,0x3F,1},{0x7F,8,0x14,0x22,0x41},
{0x7F,0x40,0x40,0x40,0x40},{0x7F,2,0xC,2,0x7F},{0x7F,4,8,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
{0x7F,9,9,9,6},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,9,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
{1,1,0x7F,1,1},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
{0x63,0x14,8,0x14,0x63},{7,8,0x70,8,7},{0x61,0x51,0x49,0x45,0x43},{0,0x7F,0x41,0x41,0},
{2,4,8,0x10,0x20},{0,0x41,0x41,0x7F,0},{4,2,1,2,4},{0x40,0x40,0x40,0x40,0x40},{0,1,2,4,0},
{0x20,0x54,0x54,0x54,0x78},{0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},
{0x38,0x44,0x44,0x48,0x7F},{0x38,0x54,0x54,0x54,0x18},{8,0x7E,9,1,2},{0x8,0x14,0x54,0x54,0x3C},
{0x7F,8,4,4,0x78},{0,0x44,0x7D,0x40,0},{0x20,0x40,0x44,0x3D,0},{0x7F,0x10,0x28,0x44,0},
{0,0x41,0x7F,0x40,0},{0x7C,4,0x18,4,0x78},{0x7C,8,4,4,0x78},{0x38,0x44,0x44,0x44,0x38},
{0x7C,0x14,0x14,0x14,8},{8,0x14,0x14,0x18,0x7C},{0x7C,8,4,4,8},{0x48,0x54,0x54,0x54,0x20},
{4,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},
{0x3C,0x40,0x30,0x40,0x3C},{0x44,0x28,0x10,0x28,0x44},{0xC,0x50,0x50,0x50,0x3C},
{0x44,0x64,0x54,0x4C,0x44},{0,8,0x36,0x41,0},{0,0,0x7F,0,0},{0,0x41,0x36,8,0},
{8,4,8,0x10,8},{0,0,0,0,0},
};

static void cmd(uint8_t c)  { uint8_t b[2] = {0x00, c}; i2c_master_transmit(s_dev, b, 2, 100); }

static void flush_page(int p)                           /* one 8px band — see render_clock() */
{
    cmd(0xB0 + p); cmd(0x00); cmd(0x10);                /* page p, column 0 */
    uint8_t line[1 + W]; line[0] = 0x40;                /* Co=0, D/C=1 -> data */
    memcpy(line + 1, s_fb + p * W, W);
    i2c_master_transmit(s_dev, line, sizeof(line), 100);
}

static void flush(void)
{
    for (int p = 0; p < PAGES; p++) flush_page(p);
}

static void put(int x, int page, char ch)
{
    if (x < 0 || x + 5 > W || page < 0 || page >= PAGES) return;
    const uint8_t *g = FONT[(ch < 0x20 || ch > 0x7F) ? 0 : ch - 0x20];
    memcpy(s_fb + page * W + x, g, 5);
    s_fb[page * W + x + 5] = 0;                          /* 1px inter-char gap */
}

static void text(int col, int row, const char *s)      /* col in chars (6px), row = page */
{
    int x = col * 6;
    for (; *s && x + 6 <= W; s++, x += 6) put(x, row, *s);
}

/* ---- 8x8 icons: column-major, bit0 = the top row (same packing as the font). Deliberately
 * chunky — at 1 bpp on a 0.96" panel, thin detail just reads as noise. ---- */
static const uint8_t IC_DROP[8]  = {0x30, 0x78, 0xFE, 0xFF, 0xFE, 0x78, 0x30, 0x00};
static const uint8_t IC_BARS[8]  = {0xC0, 0x00, 0xF0, 0x00, 0xFC, 0x00, 0xFF, 0x00};
static const uint8_t IC_WIFI[8]  = {0x01, 0x03, 0x07, 0x0F, 0x0F, 0x07, 0x03, 0x01};
static const uint8_t IC_CHIP[8]  = {0x00, 0x7E, 0x42, 0x5A, 0x5A, 0x42, 0x7E, 0x00};
static const uint8_t IC_CLOCK[8] = {0x3C, 0x42, 0x81, 0x89, 0x8F, 0x81, 0x42, 0x3C};

static void icon(int x, int page, const uint8_t *ic)
{
    if (x < 0 || x + 8 > W || page < 0 || page >= PAGES) return;
    memcpy(s_fb + page * W + x, ic, 8);
}

static void text_at(int x, int page, const char *s)     /* x in PIXELS (text() is in chars) */
{
    for (; *s && x + 6 <= W; s++, x += 6) put(x, page, *s);
}

static void row(int r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void row(int r, const char *fmt, ...)
{
    char l[26];
    va_list ap; va_start(ap, fmt);
    vsnprintf(l, sizeof(l), fmt, ap);
    va_end(ap);
    text_at(0, r, l);
}

/* Label left, value RIGHT-aligned. Single "label value" strings ran together into a wall of text;
 * a real column edge is what makes a 21-character line scannable. */
static void kv(int r, const char *k, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void kv(int r, const char *k, const char *fmt, ...)
{
    char v[22];
    va_list ap; va_start(ap, fmt);
    vsnprintf(v, sizeof(v), fmt, ap);
    va_end(ap);
    text_at(0, r, k);
    int w = (int)strlen(v) * 6;
    text_at(W - w > 0 ? W - w : 0, r, v);
}

/* ---- 2x-scaled text: doubles each glyph bit in both axes, so a glyph spans two pages ---- */
static uint16_t stretch(uint8_t b)
{
    uint16_t o = 0;
    for (int i = 0; i < 8; i++) if (b & (1u << i)) o |= (uint16_t)3u << (2 * i);
    return o;
}

static void put_big(int x, int page, char ch)           /* 10px wide, occupies page and page+1 */
{
    if (x < 0 || x + 10 > W || page < 0 || page + 1 >= PAGES) return;
    const uint8_t *g = FONT[(ch < 0x20 || ch > 0x7F) ? 0 : ch - 0x20];
    for (int c = 0; c < 5; c++) {
        uint16_t s = stretch(g[c]);
        for (int d = 0; d < 2; d++) {                   /* 2x horizontally too */
            s_fb[page * W + x + c * 2 + d]       = (uint8_t)(s & 0xFF);
            s_fb[(page + 1) * W + x + c * 2 + d] = (uint8_t)(s >> 8);
        }
    }
}

static void text_big(int x, int page, const char *s)
{
    for (; *s && x + 10 <= W; s++, x += 12) put_big(x, page, *s);
}

static int big_w(const char *s) { return (int)strlen(s) * 12 - 2; }

/* A bar whose fill is a diagonal hatch that crawls with `phase` — the 1bpp equivalent of the web
 * panel's animated wave, and the cheapest way to say "this is moving right now" on a mono panel.
 * A static 2px rail marks the empty part so the track is always visible. */
static void bar(int page, int pct, int phase)
{
    uint8_t *p = s_fb + page * W;
    int fill = pct <= 0 ? 0 : (pct >= 100 ? W : pct * W / 100);
    for (int x = 0; x < W; x++) {
        if (x < fill) {
            unsigned sh = (unsigned)(x + phase) & 7u;
            uint8_t band = 0x3C;                        /* 4px-tall stripe, rotated per column */
            p[x] = (uint8_t)((band << sh) | (band >> (8 - sh)));
        } else {
            p[x] = 0x18;                                /* empty track */
        }
    }
}

static void dur(char *out, size_t n, uint32_t s)        /* compact "2h13m" / "45s" */
{
    if      (s >= 86400) snprintf(out, n, "%lud%luh", (unsigned long)(s / 86400), (unsigned long)(s % 86400 / 3600));
    else if (s >= 3600)  snprintf(out, n, "%luh%lum", (unsigned long)(s / 3600), (unsigned long)(s % 3600 / 60));
    else if (s >= 60)    snprintf(out, n, "%lum%lus", (unsigned long)(s / 60), (unsigned long)(s % 60));
    else                 snprintf(out, n, "%lus", (unsigned long)s);
}

/* ---- pages: each fills rows 1..6; row 0 is the header, row 7 the live clock ---- */

static int s_phase;         /* hatch animation phase, advanced on every 100 ms tick */

/* The pump is the point of the device, so it gets a hero page: a 2x-scaled headline, an animated
 * progress bar, and only two supporting facts. Everything else lives on the other pages. */
static void page_pump(void)
{
    uint8_t age = 0; zn_msrc_t src = 0;
    const int m = zn_we_effective_moisture(&age, &src);

    if (zn_pump_is_on()) {
        const unsigned el = zn_pump_elapsed_s(), left = zn_pump_remaining_s();
        const unsigned tot = el + left;
        char t[12];
        snprintf(t, sizeof(t), "%02u:%02u", el / 60, el % 60);
        text_big((W - big_w(t)) / 2, 1, t);                 /* rows 1-2: the running time */
        kv(3, "stops in", "%us", left);
        bar(4, tot ? (int)(el * 100u / tot) : 0, s_phase);   /* crawls while the pump runs */
        kv(5, "mode", "%s", zn_we_is_enabled() ? "auto" : "manual");
    } else {
        text_big((W - big_w("OFF")) / 2, 1, "OFF");
        kv(3, "auto", "%s", zn_we_is_enabled() ? "ON" : "off");
        bar(4, m < 0 ? 0 : m, 0);                            /* idle: the bar shows soil, static */
        /* "today" = EVERY source. The engine's counter is automation-only (it backs the daily
         * budget), so showing it here read as 0 after a manual button dose — which looks broken. */
        kv(5, "today", "%lus %ua", (unsigned long)zn_pump_today_all_s(),
           (unsigned)zn_we_today_runs());
    }

    if (m < 0) kv(6, "soil", "--");
    else       kv(6, "soil", "%d%% %um", m, age);
}

static void page_zigbee(void)
{
    if (!zn_zigbee_is_joined()) {
        text_big((W - big_w("JOIN")) / 2, 2, "JOIN");
        kv(5, "state", "steering");
        return;
    }
    uint16_t pan = 0, sh = 0; uint8_t ch = 0; uint32_t poll = 0;
    zn_zigbee_netinfo(&pan, &sh, &ch, &poll);
    zn_zb_link_t zl; zn_zigbee_linkinfo(&zl);

    kv(1, "channel", "%u", ch);
    kv(2, "PAN",     "%04x", pan);
    kv(3, "address", "%04x", sh);
    if (zl.parent_found) kv(4, "parent", "%04x L%u", zl.parent_short, zl.parent_lqi);
    else                 kv(4, "parent", "--");
    kv(5, "signal", "%d dBm", zl.recent_rssi);
    if (zl.coord_last_age_s == UINT32_MAX) kv(6, "seen by HA", "never");
    else { char b[12]; dur(b, sizeof(b), zl.coord_last_age_s); kv(6, "seen by HA", "%s", b); }
}

#if CONFIG_ZIGNODE_ENABLE_WIFI
static void page_wifi(void)
{
    uint32_t ip = zn_wifi_ip4();
    if (!ip) {
        text_big((W - big_w("DOWN")) / 2, 2, "DOWN");
        kv(5, "state", "%d", (int)zn_wifi_state());
        return;
    }
    kv(1, "IP", "%u.%u.%u.%u", (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
       (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF));
    text_at(0, 2, CONFIG_ZIGNODE_MDNS_HOST ".local");
    uint32_t rtt = 0, sent = 0, lost = 0;
    zn_wifi_ping_stats(&rtt, &sent, &lost, NULL, 0);
    if (sent) {
        kv(3, "ping", "%lu ms", (unsigned long)rtt);
        kv(4, "loss", "%lu%%", (unsigned long)(100 * lost / sent));
    } else {
        kv(3, "ping", "--");
    }
    uint16_t left = zn_wifi_remaining_min();
    if (left) kv(5, "window", "%u min", (unsigned)left);
    else      kv(5, "window", "always on");
    kv(6, "antenna", "%s", zn_board_antenna_external() ? "external" : "on-board");
}
#endif

static void page_system(void)
{
    char b[12];
    dur(b, sizeof(b), (uint32_t)(esp_timer_get_time() / 1000000));
    kv(1, "uptime", "%s", b);

    uint32_t tot = 0, fre = 0, mn = 0, big = 0;
    zn_health_heap(&tot, &fre, &mn, &big);
    kv(2, "heap", "%lu K", (unsigned long)(fre / 1024));
    kv(3, "min heap", "%lu K", (unsigned long)(mn / 1024));

    int16_t dc = 0;
    if (zn_health_temp_dc(&dc)) kv(4, "temp", "%d.%d C", dc / 10, (dc < 0 ? -dc : dc) % 10);
    else                        kv(4, "temp", "--");
    kv(5, "cpu", "%u%%", (unsigned)zn_health_cpu_pct());
    dur(b, sizeof(b), zn_pump_total_run_s());
    kv(6, "pumped", "%s", b);
}

static void page_clock(void)
{
    time_t now = time(NULL);
    struct tm t; localtime_r(&now, &t);
    static const char *SRC[] = {"none", "Zigbee", "SNTP", "RTC"};
    zn_time_src_t s = zn_time_source();

    if (t.tm_year >= 124) { char d[16]; strftime(d, sizeof(d), "%Y-%m-%d", &t); kv(1, "date", "%s", d); }
    else                  kv(1, "date", "no clock");
    kv(2, "source", "%s", SRC[(int)s <= 3 ? (int)s : 0]);
    char b[12]; dur(b, sizeof(b), zn_time_age_s());
    kv(3, "synced", "%s ago", b);
    uint32_t zb = 0, sn = 0; int32_t off = 0, utc = 0;
    zn_time_stats(&zb, &sn, &off, &utc);
    kv(4, "zb / sntp", "%lu / %lu", (unsigned long)zb, (unsigned long)sn);
    kv(5, "drift", "%+ld s", (long)off);
    /* The zone ABBREVIATION, not just the offset: it flips CET->CEST across a DST boundary, so
     * one glance says both "which zone" and "is summer time in effect". ESP-IDF's newlib struct tm
     * has no tm_zone, so this comes from the POSIX tzname[] pair that tzset() fills, indexed by
     * whether DST is currently in effect. */
    const char *zname = tzname[(t.tm_isdst > 0) ? 1 : 0];
    kv(6, "zone", "%s %+ld", (t.tm_year >= 124 && zname && *zname) ? zname : "?", (long)(utc / 3600));
}

typedef struct { const uint8_t *ic; const char *title; void (*draw)(void); } zn_page_t;

static const zn_page_t PAGES_TBL[] = {
    { IC_DROP,  "Pump",    page_pump   },
    { IC_BARS,  "Zigbee",  page_zigbee },
#if CONFIG_ZIGNODE_ENABLE_WIFI
    { IC_WIFI,  "Wi-Fi",   page_wifi   },
#endif
    { IC_CHIP,  "System",  page_system },
    { IC_CLOCK, "Clock",   page_clock  },
};
#define NPAGES ((int)(sizeof(PAGES_TBL) / sizeof(PAGES_TBL[0])))
#define PAGE_PUMP 0             /* index of the pump page — it is pinned while the pump runs */

static int s_page;          /* current page                                     */
static int s_dwell_ticks;
static bool s_autopage;     /* carousel; off by default — the Scroll wheel pages instead */

/* Row 7 only. Split out because it runs at 10 Hz for the millisecond readout: rewriting one
 * 128-byte page costs ~3 ms on the 400 kHz bus, versus ~25 ms for the whole framebuffer — the
 * difference between a smooth clock and hogging a bus the RTC also sits on. */
static void render_clock(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm t; localtime_r(&tv.tv_sec, &t);

    memset(s_fb + 7 * W, 0, W);
    icon(0, 7, IC_CLOCK);
    char l[20];
    if (t.tm_year >= 124)
        snprintf(l, sizeof(l), "%02d:%02d:%02d.%03ld", t.tm_hour, t.tm_min, t.tm_sec,
                 (long)(tv.tv_usec / 1000));
    else
        snprintf(l, sizeof(l), "--:--:--.---");
    text_at(11, 7, l);
    if (zn_pump_is_on()) icon(W - 8, 7, IC_DROP);      /* pumping marker, visible on every page */
    flush_page(7);
}

static void render(void)
{
    memset(s_fb, 0, sizeof(s_fb));

    const zn_page_t *p = &PAGES_TBL[s_page];
    icon(0, 0, p->ic);
    text_at(11, 0, p->title);

    /* page dots, right-aligned: the current one is a taller pip */
    int x = W - NPAGES * 5;
    for (int i = 0; i < NPAGES; i++) {
        uint8_t pip = (i == s_page) ? 0x3C : 0x18;
        s_fb[x + i * 5]     = pip;
        s_fb[x + i * 5 + 1] = pip;
    }

    p->draw();
    render_clock();      /* fills row 7 and flushes it */
    flush();
}

/* Input-driven paging (the Scroll unit). Resets the dwell so a deliberate turn is never
 * immediately overridden by the carousel — nothing is more annoying than a screen that moves on
 * while you are reading the page you just chose. */
void zn_oled_page_step(int delta)
{
    if (!s_dev || !delta) return;
    s_page = (s_page + delta) % NPAGES;
    if (s_page < 0) s_page += NPAGES;      /* C's % keeps the sign; wrap backwards properly */
    s_dwell_ticks = 0;
    render();
}

void zn_oled_page_home(void)
{
    if (!s_dev) return;
    s_page = PAGE_PUMP;
    s_dwell_ticks = 0;
    render();
}

/* 100 ms heartbeat: clock every tick, full repaint every second, page turn on dwell. */
static void tick(void *arg)
{
    (void)arg;
    static int sub;
    if (!s_dev) return;

    /* While the pump is running the pump page IS the page: pin to it and stop the carousel, so a
     * glance during a run always lands on the live timer and the moving bar — never on "heap free"
     * while water is going somewhere. The dwell is held at zero so the rotation resumes cleanly
     * from a full interval once the pump stops. */
    const bool pumping = zn_pump_is_on();
    if (pumping) {
        if (s_page != PAGE_PUMP) { s_page = PAGE_PUMP; sub = 0; render(); }
        s_dwell_ticks = 0;
    } else if (!s_autopage) {
        s_dwell_ticks = 0;                 /* carousel off — the wheel drives the pages */
    } else if (++s_dwell_ticks >= CONFIG_ZIGNODE_OLED_PAGE_SECONDS * 10) {
        s_dwell_ticks = 0;
        s_page = (s_page + 1) % NPAGES;
        sub = 0;
        render();
        return;
    }

    if (++sub >= 10) { sub = 0; render(); return; }

    render_clock();
    /* Animate the pump bar between full repaints: one extra 128-byte page (~3 ms) rather than the
     * whole framebuffer (~25 ms), so a moving bar costs almost nothing on a bus the RTC shares. */
    if (pumping && s_page == PAGE_PUMP) {
        const unsigned el = zn_pump_elapsed_s(), left = zn_pump_remaining_s(), tot = el + left;
        bar(4, tot ? (int)(el * 100u / tot) : 0, ++s_phase);
        flush_page(4);
    }
}

/* A state change is more interesting than whatever page is showing — jump to Home and restart
 * the dwell so the pump/automation change is actually seen. */
static void oled_on_event(const zn_event_t *ev)
{
    (void)ev;
    if (!s_dev) return;
    s_page = 0;
    s_dwell_ticks = 0;
    render();
}

/* Orientation is applied separately (see apply_flip), so it is left out of this sequence. */
static const uint8_t INIT[] = {
    0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
    0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF,
};

/* 180 degrees on an SSD1306 is TWO commands, not one: segment remap mirrors the columns and the
 * COM scan direction mirrors the rows. Doing only one of them gives a mirror image rather than a
 * rotation — a classic way to end up with readable-but-backwards text. */
#define OLED_SEG_NORMAL  0xA1   /* column 127 -> SEG0 */
#define OLED_SEG_FLIP    0xA0
#define OLED_COM_NORMAL  0xC8   /* remapped scan: COM[N-1] -> COM0 */
#define OLED_COM_FLIP    0xC0

static bool s_flip;

static void apply_flip(void)
{
    cmd(s_flip ? OLED_SEG_FLIP : OLED_SEG_NORMAL);
    cmd(s_flip ? OLED_COM_FLIP : OLED_COM_NORMAL);
}

bool zn_oled_present(void) { return s_dev != NULL; }
bool zn_oled_flipped(void) { return s_flip; }

bool zn_oled_autopage(void) { return s_autopage; }

esp_err_t zn_oled_set_autopage(bool on)
{
    s_autopage = on;
    nvs_handle_t h;
    if (nvs_open(OLED_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, OLED_NVS_KEY_AUTOPAGE, on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "auto-paging %s", on ? "on" : "off");
    return ESP_OK;
}

esp_err_t zn_oled_set_flip(bool flipped)
{
    if (!s_dev) return ESP_ERR_NOT_SUPPORTED;
    s_flip = flipped;
    apply_flip();
    render();                                    /* redraw so it is visible without a reboot */

    nvs_handle_t h;
    if (nvs_open(OLED_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, OLED_NVS_KEY_FLIP, flipped ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "display %s", flipped ? "flipped 180" : "normal orientation");
    return ESP_OK;
}

static esp_err_t oled_init(void)
{
    i2c_master_bus_handle_t bus = zn_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = OLED_I2C_ADDR,
        .scl_speed_hz    = 400000,
    };
    esp_err_t e = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (e != ESP_OK) { ESP_LOGW(TAG, "SSD1306 not reachable: %s", esp_err_to_name(e)); s_dev = NULL; return e; }

    /* Kconfig supplies the default for a known enclosure; NVS overrides it once the user has
     * flipped it themselves, so a build default never silently undoes their choice. */
    /* A Kconfig bool set to 'n' is NOT defined as 0 — it is not defined at all, so it can only be
     * tested by the preprocessor, never read straight into a C expression. */
#if CONFIG_ZIGNODE_OLED_FLIP
    s_flip = true;
#else
    s_flip = false;
#endif
#if CONFIG_ZIGNODE_OLED_AUTO_PAGE
    s_autopage = true;
#else
    s_autopage = false;
#endif
    nvs_handle_t nh;
    if (nvs_open(OLED_NVS_NS, NVS_READONLY, &nh) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(nh, OLED_NVS_KEY_FLIP, &v) == ESP_OK) s_flip = (v != 0);
        if (nvs_get_u8(nh, OLED_NVS_KEY_AUTOPAGE, &v) == ESP_OK) s_autopage = (v != 0);
        nvs_close(nh);
    }

    for (size_t i = 0; i < sizeof(INIT); i++) cmd(INIT[i]);
    apply_flip();
    render();                                            /* first frame */

    const esp_timer_create_args_t a = { .callback = tick, .name = "oled" };
    esp_timer_create(&a, &s_tick);
    esp_timer_start_periodic(s_tick, 100000ULL);         /* 100 ms: drives the ms clock + paging */
    ESP_LOGI(TAG, "SSD1306 up @0x%02x", OLED_I2C_ADDR);
    return ESP_OK;
}

const zn_module_t zn_mod_oled = { .name = "oled", .init = oled_init, .on_event = oled_on_event };

#else  /* no display compiled in — the callers stay unconditional */

#include "oled.h"

bool      zn_oled_present(void)          { return false; }
bool      zn_oled_flipped(void)          { return false; }
esp_err_t zn_oled_set_flip(bool flipped) { (void)flipped; return ESP_ERR_NOT_SUPPORTED; }
void      zn_oled_page_step(int delta)   { (void)delta; }
void      zn_oled_page_home(void)        { }
bool      zn_oled_autopage(void)         { return false; }
esp_err_t zn_oled_set_autopage(bool on)  { (void)on; return ESP_ERR_NOT_SUPPORTED; }

#endif /* CONFIG_ZIGNODE_ENABLE_OLED && BOARD_HAS_OLED */
