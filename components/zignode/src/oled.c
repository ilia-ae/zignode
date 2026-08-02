/*
 * oled.c — SSD1306 128x64 status display (Seeed XIAO Expansion Base) over the shared I2C bus.
 *
 * A small clean-room driver (init sequence + a 1 KB framebuffer flushed page-addressed) plus a
 * public-domain 5x7 font, and a status screen: pump state + live run timer, soil moisture, the
 * Zigbee link, Wi-Fi/IP, and the mDNS name to reach the panel. Repaints on every broadcast event
 * and on a 1 s timer (for the running-pump clock). Rendering pulls the same getters the web panel
 * does; it never blocks the event path (the flush runs from the timer / a short on_event).
 *
 * EVERYTHING THAT MOVES HERE IS BUDGETED IN BUS TIME. The RTC and the Scroll unit sit on the same
 * 400 kHz bus, and a whole framebuffer is ~25 ms of it (8 pages x ~3 ms). So the animation is
 * sized against that ceiling rather than against what would look nicest:
 *
 *   ms clock + pump bar   one page at 10 Hz          ~3 ms per 100 ms tick  (unchanged)
 *   liveness pip          rides the 1 Hz repaint     0 extra
 *   change highlight      rides the 1 Hz repaint     0 extra
 *   page turn            2 frames x 6 body pages    ~36 ms, once per turn
 *   toast                 its own row, up and down   ~3 ms each way
 *
 * Nothing repaints the whole frame faster than once a second, and no animation is ever driven by
 * an input device faster than the eye can follow it (see the gap check in show_page()).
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
#include "envpro.h"
#include "asr.h"
#include "iaq.h"
#include "nvs.h"

#define OLED_NVS_NS           "plantpump"   /* shared app namespace — see nvs_store.c on the name */
#define OLED_NVS_KEY_FLIP     "oled_flip"
#define OLED_NVS_KEY_AUTOPAGE "oled_auto"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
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
static unsigned                s_ticks;           /* 100 ms ticks since boot — drives every blink */

/* ONE painter at a time. The 100 ms tick and the Scroll wheel's poll both run in the esp_timer
 * task, but a repaint is ALSO started by a BOOT-button tap (button.c's own task), a Zigbee On/Off
 * (zb_main), a web request (httpd), the watering engine (water) and a spoken word (asr):
 * pump_control fires its state callback in the CALLING task, so every one of those reaches
 * oled_on_event() -> show_page() on a task of its own, while the esp_timer task at priority 22
 * preempts the lot.
 *
 * Both halves of a repaint are shared state. s_fb is the obvious one — compose() memsets the whole
 * kilobyte while flush() is copying out of it. The SSD1306's own address pointer is the one that
 * bites: flush_buf() is FOUR I2C transactions and the driver's bus mutex only makes each one
 * atomic, so a flush_page() landing between the three address commands and the 128 bytes that
 * belong to them re-points the controller mid-write — the body row is painted over the clock row
 * and the row it was meant for is never written at all.
 *
 * The two callback paths take it with a ZERO timeout and give up rather than wait (see tick() and
 * oled_on_event() for why each must not block); everything a person triggers waits, because a
 * dropped page turn is a control that ignored you. Recursive so that the public entry points can
 * keep calling each other — zn_oled_toast() is one, and the act_* handlers use it — without the
 * caller having to know which of them already holds it. */
static SemaphoreHandle_t       s_paint;

#define PAINT_LOCK()    xSemaphoreTakeRecursive(s_paint, portMAX_DELAY)
#define PAINT_UNLOCK()  xSemaphoreGiveRecursive(s_paint)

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

/* One 8px band from an ARBITRARY buffer. The slide composes intermediate frames that never exist
 * in s_fb, so the flush cannot be hard-wired to the framebuffer. */
static void flush_buf(int p, const uint8_t *src)
{
    cmd(0xB0 + p); cmd(0x00); cmd(0x10);                /* page p, column 0 */
    uint8_t line[1 + W]; line[0] = 0x40;                /* Co=0, D/C=1 -> data */
    memcpy(line + 1, src, W);
    i2c_master_transmit(s_dev, line, sizeof(line), 100);
}

static void flush_page(int p) { flush_buf(p, s_fb + p * W); }   /* see render_clock() */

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

/* ---- 8x8 icons: column-major, bit0 = the top row (same packing as the font). Deliberately
 * chunky — at 1 bpp on a 0.96" panel, thin detail just reads as noise. ----
 *
 * Two jobs, one packing. The first group titles a page, and no two are alike at a glance: the
 * header icon is what tells you where you are BEFORE you have read the word beside it, so a
 * near-duplicate is worse than no icon. The second group appears inside a row and carries STATE —
 * whether the link is up, whether the reading can be trusted, why a start was refused. Those are
 * placed only where they say something the number does not; an icon on every row is wallpaper,
 * and wallpaper stops being read. */

/* Page headers. */
static const uint8_t IC_PUMP[8]  = {0x00, 0x03, 0x43, 0xEF, 0xEF, 0x43, 0x03, 0x00};  /* tap + falling drop */
static const uint8_t IC_BARS[8]  = {0xC0, 0xC0, 0x00, 0xF8, 0xF8, 0x00, 0xFF, 0xFF};  /* 2px signal bars    */
static const uint8_t IC_WIFI[8]  = {0x02, 0x03, 0x1B, 0xDB, 0xDB, 0x1B, 0x03, 0x02};  /* two arcs + a dot   */
static const uint8_t IC_CHIP[8]  = {0x7E, 0xFF, 0xC3, 0x5A, 0x5A, 0xC3, 0xFF, 0x7E};  /* DIP, legs + die    */
static const uint8_t IC_CLOCK[8] = {0x3C, 0x42, 0x81, 0x89, 0x8F, 0x81, 0x42, 0x3C};  /* dial + two hands   */
static const uint8_t IC_THERM[8] = {0x00, 0x00, 0x70, 0x7F, 0x7F, 0x70, 0x00, 0x00};  /* stem + bulb        */

/* The two glyphs only the BME688 pages use, gated so a board without one does not carry them —
 * an unused `static const` is a build warning, and a warning nobody can fix is a warning everybody
 * learns to ignore.
 *
 * The leaf is the one icon whose hex says nothing at all: it is a diagonal, so every column
 * differs. Tip top-right, stem bottom-left:
 *          . . . . X X X .
 *          . . . X X X X X
 *          . . X X X X X .
 *          . X X X X X . .
 *          . X X X X . . .
 *          X X X X . . . .
 *          X X . . . . . .
 *          X . . . . . . .                                                                */
#if CONFIG_ZIGNODE_ENABLE_ENVPRO
static const uint8_t IC_LEAF[8]  = {0xE0, 0x78, 0x3C, 0x3E, 0x1F, 0x0F, 0x07, 0x02};
static const uint8_t IC_GAUGE[8] = {0x80, 0x90, 0xB0, 0xFF, 0xFF, 0xB0, 0x90, 0x80};  /* arrow onto a plate */
#endif

/* In-row state. */
static const uint8_t IC_DROP[8]    = {0x30, 0x78, 0xFE, 0xFF, 0xFE, 0x78, 0x30, 0x00};
static const uint8_t IC_DROP_SM[8] = {0x00, 0x00, 0x38, 0x7C, 0x38, 0x00, 0x00, 0x00};
static const uint8_t IC_HOUR[8]    = {0x81, 0xC3, 0xE7, 0xFF, 0xFF, 0xE7, 0xC3, 0x81};  /* hourglass          */
static const uint8_t IC_LOCK[8]    = {0xF8, 0xFE, 0xFF, 0xD9, 0xD9, 0xFF, 0xFE, 0xF8};  /* padlock + keyhole  */
/* Link and its broken twin differ only in the two middle columns, so the pair reads as one idea
 * with the bar cut — which is the point: joined and not-joined must be told apart peripherally. */
static const uint8_t IC_LINK[8]    = {0x3C, 0x3C, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x3C};
static const uint8_t IC_BROKEN[8]  = {0x3C, 0x3C, 0x18, 0x00, 0x00, 0x18, 0x3C, 0x3C};

/* Filled triangle with the exclamation knocked OUT of it, because a hollow outline at this size
 * closes up into a blob:
 *          . . . X X . . .
 *          . . X X X X . .
 *          . . X . . X . .
 *          . X X . . X X .
 *          . X X . . X X .
 *          X X X X X X X X
 *          X X X . . X X X
 *          X X X X X X X X                                                                */
static const uint8_t IC_WARN[8]    = {0xE0, 0xF8, 0xFE, 0xA3, 0xA3, 0xFE, 0xF8, 0xE0};

/* Voice pages. A capsule on a stand, and a speech bubble with a tail — both need to survive being
 * 8px wide next to a word, so they are solid shapes rather than outlines. */
static const uint8_t IC_MIC[8]     = {0x00, 0x80, 0x0F, 0xFF, 0xFF, 0x0F, 0x80, 0x00};
static const uint8_t IC_SPEAK[8]   = {0x1E, 0xFF, 0x3F, 0x3F, 0x3F, 0x3F, 0x1E, 0x00};

static void icon(int x, int page, const uint8_t *ic)
{
    if (x < 0 || x + 8 > W || page < 0 || page >= PAGES) return;
    memcpy(s_fb + page * W + x, ic, 8);
}

/* x is in PIXELS, not character cells: the icon gutter and the right-aligned value column below
 * both land off the 6px grid, so a cell-addressed variant would have no callers left. */
static void text_at(int x, int page, const char *s)
{
    for (; *s && x + 6 <= W; s++, x += 6) put(x, page, *s);
}

/* Flip a span of one row to black-on-white. On a mono panel inversion is the only "highlight"
 * there is — no colour, no weight, no dimming — so it does double duty: the changed-value flash
 * and the toast slab are both this, and nothing else on screen is ever inverted, which is what
 * keeps it meaning "look here". */
static void invert(int page, int x, int w)
{
    if (page < 0 || page >= PAGES) return;
    if (x < 0) { w += x; x = 0; }
    if (x + w > W) w = W - x;
    for (int i = 0; i < w; i++) s_fb[page * W + x + i] ^= 0xFF;
}

/* Label left, value RIGHT-aligned. Single "label value" strings ran together into a wall of text;
 * a real column edge is what makes a 21-character line scannable.
 *
 * The first 10 px are an icon gutter, reserved on EVERY row including the ones with no icon: a
 * left edge that jumps in and out by eight pixels from row to row is harder to read than a blank
 * strip, and it would make an icon appearing (a fault, a lock) shove the whole line sideways
 * instead of just appearing. */
#define ICOL 10

/* Change highlighting is OPT-IN, and that is the whole design. Half the values on this display
 * tick every second by nature — uptime, "synced 45s ago", the run timer — and flashing those
 * would leave the screen permanently strobing and the flash meaning nothing. So kvw() marks the
 * rows whose change is an EVENT (the IP came up, the parent changed, the air band moved) and
 * everything else uses kv()/kvi() and stays still. */
static char    s_seen[PAGES][22];   /* last value drawn on this row, for change detection  */
static uint8_t s_flash[PAGES];      /* repaints left with this row's value inverted        */

static void kv_core(int r, const uint8_t *ic, bool watch, const char *k, const char *fmt, va_list ap)
    __attribute__((format(printf, 5, 0)));
static void kv_core(int r, const uint8_t *ic, bool watch, const char *k, const char *fmt, va_list ap)
{
    char v[22];
    vsnprintf(v, sizeof(v), fmt, ap);

    if (ic) icon(0, r, ic);
    text_at(ICOL, r, k);
    const int w = (int)strlen(v) * 6;
    const int x = (W - w > ICOL) ? W - w : ICOL;
    text_at(x, r, v);

    if (!watch || r < 0 || r >= PAGES) return;
    /* An empty slot means "no baseline yet" — the state right after a page turn, when every value
     * on screen is new and flashing all six of them would say precisely nothing. */
    if (s_seen[r][0] && strcmp(s_seen[r], v) != 0) s_flash[r] = 1;
    snprintf(s_seen[r], sizeof(s_seen[r]), "%s", v);
    if (s_flash[r]) invert(r, x - 2, w + 2);
}

static void kv(int r, const char *k, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void kv(int r, const char *k, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    kv_core(r, NULL, false, k, fmt, ap);
    va_end(ap);
}

static void kvi(int r, const uint8_t *ic, const char *k, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void kvi(int r, const uint8_t *ic, const char *k, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    kv_core(r, ic, false, k, fmt, ap);
    va_end(ap);
}

static void kvw(int r, const uint8_t *ic, const char *k, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void kvw(int r, const uint8_t *ic, const char *k, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    kv_core(r, ic, true, k, fmt, ap);
    va_end(ap);
}

static void forget_values(void)   /* on a page turn: no baseline, so nothing false-flashes */
{
    memset(s_seen, 0, sizeof(s_seen));
    memset(s_flash, 0, sizeof(s_flash));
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

/* Liveness. A page of steady numbers looks exactly like a wedged one, and the millisecond clock
 * only proves the TIMER still fires — it is drawn by its own partial flush and would keep ticking
 * over a frozen page. This pip is drawn by the same pass that draws the page, so it stops the
 * instant the page stops being composed, which is the failure it is there to expose.
 *
 * A 2x2 satellite one eighth of a turn per second around a static hub. It rides the repaint that
 * happens every second anyway, so it costs no bus time at all. */
static const uint8_t SPIN_C[8] = {3, 5, 6, 5, 3, 1, 0, 1};   /* left column of the pip */
static const uint8_t SPIN_R[8] = {0, 1, 3, 5, 6, 5, 3, 1};   /* top row of it          */

static void spinner(int x, int page, unsigned ph)
{
    if (x < 0 || x + 8 > W || page < 0 || page >= PAGES) return;
    uint8_t *p = s_fb + page * W + x;
    p[3] |= 0x18; p[4] |= 0x18;                              /* the hub it turns around */
    ph &= 7u;
    const uint8_t m = (uint8_t)(3u << SPIN_R[ph]);
    p[SPIN_C[ph]]     |= m;
    p[SPIN_C[ph] + 1] |= m;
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

/* The one icon slot on the Pump page carries WHY a start would be refused, in the order that
 * matters: a maintenance lock outranks a dry tank, which outranks a cooldown that clears on its
 * own. Nothing to say gives no icon — see the gutter note above. */
static const uint8_t *pump_gate_ic(void)
{
    const uint8_t fl = zn_pump_status_flags();
    if (fl & PUMP_FLAG_INHIBITED)                               return IC_LOCK;
    if (fl & (PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_SENSOR_FAULT)) return IC_WARN;
    if (fl & PUMP_FLAG_COOLDOWN)                                return IC_HOUR;
    return NULL;
}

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
        kvi(3, IC_HOUR, "stops in", "%us", left);
        bar(4, tot ? (int)(el * 100u / tot) : 0, s_phase);   /* crawls while the pump runs */
        kvi(5, pump_gate_ic(), "mode", "%s", zn_we_is_enabled() ? "auto" : "manual");
    } else {
        text_big((W - big_w("OFF")) / 2, 1, "OFF");
        /* Not watched, and deliberately: every pump/automation change is a broadcast event, which
         * jumps here and wipes the baseline anyway. A highlight that can never fire is a lie about
         * how the screen works. The watched rows are the ones NO event announces — the IP, the
         * parent, the air band, which clock is in charge. */
        kvi(3, pump_gate_ic(), "auto", "%s", zn_we_is_enabled() ? "ON" : "off");
        bar(4, m < 0 ? 0 : m, 0);                            /* idle: the bar shows soil, static */
        /* "today" = EVERY source. The engine's counter is automation-only (it backs the daily
         * budget), so showing it here read as 0 after a manual button dose — which looks broken. */
        kv(5, "today", "%lus %ua", (unsigned long)zn_pump_today_all_s(),
           (unsigned)zn_we_today_runs());
    }

    /* A missing reading is a fault, not a blank: the warning triangle says the engine is running
     * fail-closed on moisture rather than that the plant happens to be at 0%. */
    if (m < 0) kvi(6, IC_WARN, "soil", "--");
    else       kvi(6, IC_DROP, "soil", "%d%% %um", m, age);
}

/* Longer than any sane coordinator poll, short enough that a device Home Assistant has quietly
 * forgotten is flagged before the plant is. */
#define ZB_STALE_S 900

static void page_zigbee(void)
{
    if (!zn_zigbee_is_joined()) {
        text_big((W - big_w("JOIN")) / 2, 2, "JOIN");
        kvi(5, IC_BROKEN, "state", "steering");
        return;
    }
    uint16_t pan = 0, sh = 0; uint8_t ch = 0; uint32_t poll = 0;
    zn_zigbee_netinfo(&pan, &sh, &ch, &poll);
    zn_zb_link_t zl; zn_zigbee_linkinfo(&zl);

    kv(1, "channel", "%u", ch);
    kv(2, "PAN",     "%04x", pan);
    /* Watched: our short address changes only when we rejoin, which is worth noticing. The LQI on
     * the next row moves with every poll, so that one is deliberately NOT watched. */
    kvw(3, NULL, "address", "%04x", sh);
    if (zl.parent_found) kvi(4, IC_LINK,   "parent", "%04x L%u", zl.parent_short, zl.parent_lqi);
    else                 kvi(4, IC_BROKEN, "parent", "--");
    kv(5, "signal", "%d dBm", zl.recent_rssi);
    if (zl.coord_last_age_s == UINT32_MAX) kvi(6, IC_WARN, "seen by HA", "never");
    else {
        char b[12]; dur(b, sizeof(b), zl.coord_last_age_s);
        kvi(6, zl.coord_last_age_s > ZB_STALE_S ? IC_WARN : NULL, "seen by HA", "%s", b);
    }
}

#if CONFIG_ZIGNODE_ENABLE_WIFI
static void page_wifi(void)
{
    uint32_t ip = zn_wifi_ip4();
    if (!ip) {
        /* The raw enum used to be printed as a bare number, which told the person standing in
         * front of the device nothing. The word is the same information at the same width. */
        static const char *WST[] = {"off", "connecting", "connected", "refused", "failed", "disabled"};
        const int st = (int)zn_wifi_state();
        text_big((W - big_w("DOWN")) / 2, 2, "DOWN");
        kvi(5, (st == ZN_WIFI_REFUSED || st == ZN_WIFI_FAILED) ? IC_WARN
             : (st == ZN_WIFI_CONNECTING)                      ? IC_HOUR : IC_BROKEN,
            "state", "%s", WST[(st >= 0 && st < 6) ? st : 0]);
        return;
    }
    kvw(1, IC_LINK, "IP", "%u.%u.%u.%u", (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
        (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF));
    kv(2, "host", "%s", CONFIG_ZIGNODE_MDNS_HOST ".local");
    uint32_t rtt = 0, sent = 0, lost = 0;
    zn_wifi_ping_stats(&rtt, &sent, &lost, NULL, 0);
    if (sent) {
        const unsigned long pct = 100UL * lost / sent;
        kv(3, "ping", "%lu ms", (unsigned long)rtt);
        /* One lost packet in ten is where a Wi-Fi/Zigbee coexistence problem stops being a
         * curiosity and starts eating commands, so that is where the triangle appears. */
        kvi(4, pct >= 10 ? IC_WARN : NULL, "loss", "%lu%%", pct);
    } else {
        kvi(3, IC_HOUR, "ping", "--");
    }
    /* Reached only with an IP, so no minutes left means the radio is up with no deadline — and that
     * earns a triangle either way. A permanently associated station is the configuration Espressif
     * grades as unstable alongside a Zigbee router, so the page should say so every time it is
     * looked at, not once in the boot log.
     *
     * "held" and "always on" are named apart because the difference decides what to do about it:
     * held goes away by itself at the next reboot, always-on is in the build and will not. */
    /* #if, not a ternary: a Kconfig bool that is `n` is not defined at all, so referring to it in an
     * expression does not compile. */
#if CONFIG_ZIGNODE_WIFI_ALWAYS_ON
    static const char *const NO_DEADLINE = "always on";
#else
    static const char *const NO_DEADLINE = "held open";
#endif
    uint16_t left = zn_wifi_remaining_min();
    if (left) kvi(5, IC_HOUR, "window", "%u min", (unsigned)left);
    else      kvi(5, IC_WARN, "window", "%s", NO_DEADLINE);
    kv(6, "antenna", "%s", zn_board_antenna_external() ? "external" : "on-board");
}
#endif

/* A round number, well above the couple of kilobytes where allocations genuinely start failing,
 * so the triangle shows up while there is still room to react rather than as a post-mortem. */
#define HEAP_LOW_B (24 * 1024)

static void page_system(void)
{
    char b[12];
    dur(b, sizeof(b), (uint32_t)(esp_timer_get_time() / 1000000));
    kvi(1, IC_HOUR, "uptime", "%s", b);

    uint32_t tot = 0, fre = 0, mn = 0, big = 0;
    zn_health_heap(&tot, &fre, &mn, &big);
    kv(2, "heap", "%lu K", (unsigned long)(fre / 1024));
    kvi(3, mn < HEAP_LOW_B ? IC_WARN : NULL, "min heap", "%lu K", (unsigned long)(mn / 1024));

    int16_t dc = 0;
    if (zn_health_temp_dc(&dc)) kvi(4, IC_THERM, "temp", "%d.%d C", dc / 10, (dc < 0 ? -dc : dc) % 10);
    else                        kvi(4, IC_THERM, "temp", "--");
    /* 255 is the "run-time stats not compiled in" sentinel, not a CPU that is 255% busy — printing
     * it as a percentage made the healthiest board on the bench look like the sickest. */
    const uint8_t cpu = zn_health_cpu_pct();
    if (cpu == 255) kv(5, "cpu", "--");
    else            kvi(5, cpu >= 90 ? IC_WARN : NULL, "cpu", "%u%%", (unsigned)cpu);
    dur(b, sizeof(b), zn_pump_total_run_s());
    kvi(6, IC_DROP, "pumped", "%s", b);
}

/* A minute of disagreement between two clocks is not jitter, it is one of them being wrong — and
 * a "06:00 on weekdays" watering rule is the thing that pays for it. */
#define DRIFT_WARN_S 60

static void page_clock(void)
{
    time_t now = time(NULL);
    struct tm t; localtime_r(&now, &t);
    static const char *SRC[] = {"none", "Zigbee", "SNTP", "RTC"};
    /* The icon says WHICH clock is in charge without reading the word: a linked pair for the
     * coordinator, the Wi-Fi fan for SNTP, a chip for the battery-backed RTC. */
    static const uint8_t *const SRC_IC[] = {IC_WARN, IC_LINK, IC_WIFI, IC_CHIP};
    const int s = ((int)zn_time_source() <= 3) ? (int)zn_time_source() : 0;

    if (t.tm_year >= 124) {
        char d[16]; strftime(d, sizeof(d), "%Y-%m-%d", &t);
        kvi(1, NULL, "date", "%s", d);
    } else {
        kvi(1, IC_WARN, "date", "no clock");
    }
    /* The coin cell rides on the SOURCE row rather than taking one of its own: it is the thing that
     * makes "RTC" possible, and six rows are already spoken for. Shown only where a clock chip
     * answered — on a board without one the parenthesis would be noise about absent hardware.
     * There is no voltage to show: the PCF8563 has no ADC and no battery register, only the VL bit
     * that says whether power was lost since the last write. That bit IS the answer, and pretending
     * to a number would be inventing precision the chip does not have. */
    const zn_rtc_state_t bat = zn_rtc_state();
    if (bat == ZN_RTC_ABSENT) kvw(2, SRC_IC[s], "source", "%s", SRC[s]);
    else kvw(2, bat == ZN_RTC_LOST ? IC_WARN : SRC_IC[s], "source", "%s (bat %s)", SRC[s],
             bat == ZN_RTC_HOLDING ? "ok" : "dead");
    char b[12]; dur(b, sizeof(b), zn_time_age_s());
    kvi(3, IC_HOUR, "synced", "%s ago", b);
    uint32_t zb = 0, sn = 0; int32_t off = 0, utc = 0;
    zn_time_stats(&zb, &sn, &off, &utc);
    kv(4, "zb/sntp", "%lu / %lu", (unsigned long)zb, (unsigned long)sn);
    kvi(5, (off > DRIFT_WARN_S || off < -DRIFT_WARN_S) ? IC_WARN : NULL, "drift", "%+ld s", (long)off);
    /* The zone ABBREVIATION, not just the offset: it flips CET->CEST across a DST boundary, so
     * one glance says both "which zone" and "is summer time in effect". ESP-IDF's newlib struct tm
     * has no tm_zone, so this comes from the POSIX tzname[] pair that tzset() fills, indexed by
     * whether DST is currently in effect. */
    const char *zname = tzname[(t.tm_isdst > 0) ? 1 : 0];
    kv(6, "zone", "%s %+ld", (t.tm_year >= 124 && zname && *zname) ? zname : "?", (long)(utc / 3600));
}


#if CONFIG_ZIGNODE_ENABLE_ENVPRO
static void page_env(void)
{
    zn_env_t e;
    if (!zn_env_read(&e)) {
        text_big((W - big_w("ENV")) / 2, 2, "ENV");
        kvi(5, zn_env_present() ? IC_HOUR : IC_BROKEN, "state", "%s",
            zn_env_present() ? "warming up" : "absent");
        return;
    }
    /* No thermometer here even though there is an obvious one to use: this page's HEADER is the
     * thermometer, in the same 10px gutter one row up, and the two stacked read as a stutter
     * rather than as two facts. The rows below get icons because their quantities differ from what
     * the header already said. */
    /* The sign is printed on its own because the integer part cannot carry it: -50 (-0.5 C)
     * truncates towards zero to a plain 0, so the row read "0.5 C" over the exact band where the
     * sign IS the reading — is it freezing. Colder than -1 C the quotient signs itself. */
    const int tmag = (e.temp_c100 < 0) ? -e.temp_c100 : e.temp_c100;
    kv(1, "temp", "%s%d.%d C", e.temp_c100 < 0 ? "-" : "", tmag / 100, tmag % 100 / 10);
    kvi(2, IC_DROP, "humidity", "%lu.%lu %%", (unsigned long)(e.rh_m1000 / 1000),
        (unsigned long)(e.rh_m1000 % 1000) / 100);
    /* hPa, not Pa: 91499 Pa means nothing at a glance, 915.0 hPa does. */
    kvi(3, IC_GAUGE, "pressure", "%lu.%lu hPa", (unsigned long)(e.press_pa / 100),
        (unsigned long)(e.press_pa % 100) / 10);
    /* Gas RESISTANCE, labelled as such — this is the measured quantity. The derived indices live
     * on the Air page, deliberately separated so the raw figure is never mistaken for a calibrated
     * one. Higher resistance means cleaner air. The hourglass is the honest icon while the heater
     * is still climbing to 320 C: the number is not wrong, it does not exist yet. */
    if (!e.gas_valid)           kvi(4, IC_HOUR, "gas", "heating");
    else if (e.gas_ohm >= 1000) kvi(4, IC_LEAF, "gas", "%lu kohm", (unsigned long)(e.gas_ohm / 1000));
    else                        kvi(4, IC_LEAF, "gas", "%lu ohm", (unsigned long)e.gas_ohm);
    char b[12]; dur(b, sizeof(b), e.age_s);
    kv(5, "read", "%s ago", b);
}

/* Air quality: the derived indices, with the IAQ number set large because it is the one figure
 * a passer-by reads. Bosch's own IAQ bands are used for the word so it matches every other
 * BME688 device the user may own. */
static void page_air(void)
{
    zn_iaq_t q;
    if (!zn_iaq_get(&q)) {
        text_big((W - big_w("AIR")) / 2, 2, "AIR");
        kvi(5, zn_env_present() ? IC_HOUR : IC_BROKEN, "state", "%s",
            zn_env_present() ? "heating" : "absent");
        return;
    }

    static const char *BAND[] = {"excellent", "good", "light", "moderate", "heavy", "severe"};
    const int bi = q.iaq <= 50 ? 0 : q.iaq <= 100 ? 1 : q.iaq <= 150 ? 2
                 : q.iaq <= 200 ? 3 : q.iaq <= 300 ? 4 : 5;

    char n[8];
    snprintf(n, sizeof(n), "%u", (unsigned)q.iaq);
    text_big((W - big_w(n)) / 2, 1, n);

    /* Watched, and the icon appears only from Bosch's "moderate" band upwards — the leaf is
     * already the page header one row up, so repeating it here would say nothing, while a triangle
     * that shows up ONLY when the air is worth acting on is read the moment it appears. The band
     * changes a handful of times a day, so the flash marks a real event rather than sensor noise. */
    kvw(3, bi >= 3 ? IC_WARN : NULL, "air", "%s", BAND[bi]);
    /* A number the sensor has not earned yet is worse than no number, so the burn-in is shown
     * rather than hidden — an estimate flagged "low" is honest, a bare 42 is not. */
    if (q.accuracy < ZN_IAQ_HIGH) {
        static const char *ACC[] = {"unreliable", "low", "medium", "high"};
        if (q.warmup_s) kvi(4, IC_HOUR, "warmup", "%us", (unsigned)q.warmup_s);
        else            kvi(4, IC_WARN, "trust", "%s", ACC[q.accuracy]);
    } else {
        kv(4, "trust", "high");
    }
    kv(5, "eCO2 ~", "%u ppm", (unsigned)q.eco2_ppm);
    kv(6, "bVOC ~", "%lu.%02lu ppm", (unsigned long)(q.bvoc_ppb / 1000),
       (unsigned long)(q.bvoc_ppb % 1000) / 10);
}
#endif

#if CONFIG_ZIGNODE_ENABLE_ASR
/* ---- the voice unit, on two pages -----------------------------------------------------------
 *
 * Two rather than one because they answer different questions and a 21-character line cannot serve
 * both. "Voice" answers *did it hear me* — the state of the link and what came in. "Say" answers
 * *what am I allowed to say*, which is the question nobody can guess: none of the unit's 42 built-in
 * words is a word for water or plants, so the phrases that drive a pump are not the ones a person
 * standing in front of a plant would try.
 *
 * A cheat sheet on the device matters more here than for any other page. Every other input tells you
 * its options — the wheel has pages, the panel has buttons — but a microphone offers no menu, and a
 * phrase that is not in the table is indistinguishable from a unit that is not listening. */

static void page_voice(void)
{
    zn_asr_t a;
    if (!zn_asr_read(&a)) {
        text_big((W - big_w("VOICE")) / 2, 2, "VOICE");
        kvi(5, IC_BROKEN, "port", "not open");
        return;
    }

    /* "Present" is proof-of-frame, not proof-of-cable, so the three cases are named apart: a silent
     * port with rising stray bytes is a framing or baud fault, a silent port with none is a unit
     * that is not talking, and neither is the same as working. */
    if (zn_asr_present())     kvi(1, IC_MIC,    "unit", "listening");
    else if (a.stray)         kvi(1, IC_WARN,   "unit", "noise, no frames");
    else                      kvi(1, IC_BROKEN, "unit", "silent");

    if (!zn_asr_wake_gated())      kvi(2, IC_LOCK, "commands", "always");
    else {
        const uint16_t left = zn_asr_wake_left_s();
        if (left) kvi(2, IC_HOUR, "commands", "open %us", (unsigned)left);
        else      kvi(2, IC_LOCK, "commands", "say wake word");
    }

    if (a.stray) kvi(3, IC_WARN, "heard / stray", "%lu / %lu",
                     (unsigned long)a.count, (unsigned long)a.stray);
    else         kv(3, "heard", "%lu", (unsigned long)a.count);

    /* The log is the point of this page. Three entries is what the remaining rows hold, and the
     * ages are what make it readable — two identical phrases mean nothing without them. */
    zn_asr_hist_t h[3];
    const int n = zn_asr_history(h, 3);
    if (n == 0) {
        kv(5, "log", "nothing yet");
        return;
    }
    for (int i = 0; i < n; i++) {
        char ago[12];
        dur(ago, sizeof(ago), h[i].age_s);
        if (h[i].text) kv(4 + i, h[i].text, "%s", ago);
        else           kv(4 + i, "unknown id", "0x%02x %s", h[i].id, ago);
    }
}

static void page_say(void)
{
    /* Written as things to SAY, not as a command reference: the left column is the phrase and the
     * right is what it does, because somebody reading this is about to speak, not to look up an ID.
     * Only the words this firmware acts on are listed — the unit knows 42, and printing the other 30
     * would be a menu of things that do nothing. */
    /* The wake window sits on the wake line rather than in a footnote: "say this, then you have N
     * seconds" is one instruction, and splitting it across the page made it read as two. */
    if (zn_asr_wake_gated())
        kvi(1, IC_SPEAK, "\"hi, M five\"", "then %us", (unsigned)CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S);
    else
        kvi(1, IC_SPEAK, "\"hi, M five\"", "no gate");
    kv(2, "\"turn on\" / \"start\"", "%us", (unsigned)CONFIG_ZIGNODE_ASR_DOSE_S);
    kv(3, "\"one\" .. \"nine\"", "n x%us", (unsigned)CONFIG_ZIGNODE_ASR_NUMBER_STEP_S);
    kvi(4, IC_WARN, "\"stop\" / \"turn off\"", "now");
    kv(5, "\"ok\"", "status");
    /* Listed because it is the one built-in word that fixes a complaint about the device itself, and
     * because SAYING it is the reliable route — sending the same id over the wire is undocumented
     * (ZIGNODE_ASR_VOLUME), so the phrase is what gets printed where somebody can act on it. */
    kv(6, "\"minimum volume\"", "quieter");
}
#endif

/* ---- page actions: what a press MEANS on the page you happen to be looking at ------------------
 *
 * Each returns whether it did something, and each says on screen what it did or why it would not —
 * the wheel has no display of its own, so an unacknowledged press is indistinguishable from a
 * broken one. Where the useful action needs firmware that does not exist yet the intent is written
 * down HERE and the function reports the gap, because inventing a plausible-looking API for a
 * page-table entry is how a stub ends up shipped as if it worked. */

/* A deliberately SMALL dose. What starts it is a click on a wheel, so the cost of catching it by
 * accident has to be a splash and not a flood; anything longer belongs in the program or the web
 * panel where it can be typed and reconsidered. The max-runtime watchdog clamps it either way. */
#define OLED_DOSE_S 10

static bool act_pump(void)
{
    if (zn_pump_is_on()) {
        const bool ok = (zn_pump_set(false) == ESP_OK);
        zn_oled_toast(ok ? "pump stopped" : "stop failed");
        return ok;
    }
    if (zn_pump_run_for(OLED_DOSE_S, true) == ESP_OK) {
        char m[22];
        snprintf(m, sizeof(m), "dosing %us", (unsigned)OLED_DOSE_S);
        zn_oled_toast(m);
        return true;
    }
    /* Routing this through zn_pump_run_for() rather than the GPIO is what makes the refusal real,
     * so the refusal is worth naming: "nothing happened" is the one message that helps nobody. */
    const uint8_t fl = zn_pump_status_flags();
    zn_oled_toast(fl & PUMP_FLAG_INHIBITED    ? "locked: update"
                : fl & PUMP_FLAG_DRYRUN_BLOCK ? "no water"
                : fl & PUMP_FLAG_COOLDOWN     ? "cooling down"
                                              : "start refused");
    return false;
}

/* INTENT: a non-destructive "rejoin now" — drop the parent and re-steer while keeping the
 * bindings. zigbee_device.h offers only zn_zigbee_factory_reset(), which ERASES the network and is
 * far too destructive to sit under a single click, so this reports the gap rather than either
 * inventing an API or quietly doing the destructive thing to whoever pressed. */
static bool act_zigbee(void)
{
    zn_oled_toast("no rejoin yet");
    return false;
}

#if CONFIG_ZIGNODE_ENABLE_WIFI
/* Three states, not two, because the two-state version could only ever offer a TIMED window — and a
 * timed window is the wrong answer for the case the wheel exists to serve. Standing at the device
 * flashing firmware or reading the panel, having the radio drop mid-task is the failure, and there
 * was no way to say "just stay up" without rebuilding with WIFI_ALWAYS_ON.
 *
 *   closed  ->  open for the configured window   ("wifi 15 min")
 *   window  ->  held open, no auto-close         ("wifi stays on")
 *   held    ->  closed                           ("wifi off")
 *
 * The hold is not persisted (see ZN_WIFI_HOLD_OPEN), so the worst a forgotten press costs is one
 * uptime rather than a node that is associated forever. */
static bool act_wifi(void)
{
    const zn_wifi_state_t st = zn_wifi_state();
    const bool up = (st == ZN_WIFI_CONNECTED || st == ZN_WIFI_CONNECTING);

    if (up && zn_wifi_held()) {
        zn_wifi_close();
        zn_oled_toast("wifi off");
        return true;
    }
    if (up) {
        if (zn_wifi_open(ZN_WIFI_HOLD_OPEN) == ESP_OK) {
            zn_oled_toast("wifi stays on");
            return true;
        }
        /* Already associated, so the pump interlock is the only thing that refuses here — and
         * refusing to REMOVE a deadline while the radio is up would be a strange place to stop. */
        zn_oled_toast(zn_pump_is_on() ? "not while pumping" : "hold failed");
        return false;
    }
    if (zn_wifi_open(CONFIG_ZIGNODE_WIFI_WINDOW_MAX_MIN) == ESP_OK) {
        char m[22];
        snprintf(m, sizeof(m), "wifi %u min", (unsigned)CONFIG_ZIGNODE_WIFI_WINDOW_MAX_MIN);
        zn_oled_toast(m);
        return true;
    }
    /* The documented refusal is "the pump is running" (an update reboots the device), so say that
     * rather than an error code nobody can look up from the front of an enclosure. */
    zn_oled_toast(zn_pump_is_on() ? "not while pumping" : "wifi failed");
    return false;
}
#endif

#if CONFIG_ZIGNODE_ENABLE_ENVPRO
/* INTENT: drop the learned clean-air baseline and restart the burn-in — the fix for a sensor that
 * spent a week beside a tin of solvent and now calls fresh air "moderate". iaq.h has load, save
 * and update but no reset, and faking one by feeding zn_iaq_update() an invented resistance would
 * corrupt the very baseline the press was meant to clear. */
static bool act_air(void)
{
    zn_oled_toast("no iaq reset yet");
    return false;
}
#endif

#if CONFIG_ZIGNODE_ENABLE_ASR
/* Re-run the wiring probe. Worth a button because this unit is the one peripheral that cannot be
 * polled: no address, no ID register, nothing to read. Until it recognises something there is no way
 * to tell "plugged in and waiting" from "unplugged an hour ago" — except by making it answer.
 * It replies out loud too, so this doubles as a speaker check. */
static bool act_voice(void)
{
    if (!zn_asr_probe()) { zn_oled_toast("port not open"); return false; }
    /* Deliberately not "unit ok": the frame comes back on the listener task some milliseconds from
     * now, so claiming success here would be reporting a result that has not happened yet. The page
     * itself shows the answer on its next repaint. */
    zn_oled_toast("probe sent");
    return true;
}
#endif

/* The coordinator is the only clock this can ask on demand: SNTP re-syncs itself while the Wi-Fi
 * window is open and has no "now" entry point, and the RTC is a fallback that is written TO. */
static bool act_clock(void)
{
    zn_time_request_zigbee();
    zn_oled_toast("time requested");
    return true;
}

typedef struct {
    const uint8_t *ic;
    const char    *title;
    void         (*draw)(void);
    bool         (*action)(void);   /* NULL = this page has nothing to do; see zn_oled_action() */
} zn_page_t;

static const zn_page_t PAGES_TBL[] = {
    { IC_PUMP,  "Pump",    page_pump,   act_pump   },
    { IC_BARS,  "Zigbee",  page_zigbee, act_zigbee },
#if CONFIG_ZIGNODE_ENABLE_WIFI
    { IC_WIFI,  "Wi-Fi",   page_wifi,   act_wifi   },
#endif
#if CONFIG_ZIGNODE_ENABLE_ENVPRO
    { IC_THERM, "Climate", page_env,    NULL       },
    { IC_LEAF,  "Air",     page_air,    act_air    },
#endif
#if CONFIG_ZIGNODE_ENABLE_ASR
    /* "Say" sits immediately after "Voice" so one detent from the log lands on the cheat sheet —
     * the two questions ("did it hear me", "what do I say") get asked in that order. */
    { IC_MIC,   "Voice",   page_voice,  act_voice  },
    { IC_SPEAK, "Say",     page_say,    NULL       },
#endif
    { IC_CHIP,  "System",  page_system, NULL       },
    { IC_CLOCK, "Clock",   page_clock,  act_clock  },
};
#define NPAGES ((int)(sizeof(PAGES_TBL) / sizeof(PAGES_TBL[0])))
#define PAGE_PUMP 0             /* index of the pump page — it is pinned while the pump runs */

static int s_page;          /* current page                                     */
static int s_dwell_ticks;
static bool s_autopage;     /* carousel; off by default — the Scroll wheel pages instead */
static unsigned s_alive;    /* liveness pip position; one step per second */

/* ---- the toast overlay ---- */
#define TOAST_ROW   4       /* mid-screen, and the one row no page uses for a headline */
#define TOAST_TICKS 20      /* 2 s at the 100 ms tick: long enough to read six words, short
                             * enough that it is gone before you look up again */

static char    s_toast[22];
static uint8_t s_toast_ticks;

static void toast_draw(void)
{
    memset(s_fb + TOAST_ROW * W, 0, W);
    int w = (int)strlen(s_toast) * 6;
    if (w > W) w = W;
    text_at((W - w) / 2, TOAST_ROW, s_toast);
    invert(TOAST_ROW, 0, W);        /* black text on a white slab — see invert() */
}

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
    /* The pumping marker breathes, swapping size every 400 ms. It is the one moving thing visible
     * from EVERY page, so "is it still running" never costs a page turn — and it rides the clock's
     * own partial flush, so the pulse is free. */
    if (zn_pump_is_on()) icon(W - 8, 7, (s_ticks & 4u) ? IC_DROP_SM : IC_DROP);
    flush_page(7);
}

/* Build the frame without touching the bus. Split out from render() because a page turn needs the
 * NEW frame in hand while the OLD one is still on the glass. */
static void compose(void)
{
    /* Age the highlights BEFORE drawing, so a value flagged during this pass is inverted in this
     * frame and plain in the next: exactly one repaint, i.e. about a second. */
    for (int r = 0; r < PAGES; r++) if (s_flash[r]) s_flash[r]--;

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
    spinner(x - 11, 0, s_alive);

    p->draw();
    if (s_toast_ticks) toast_draw();      /* last: it is an overlay, not a row of the page */
}

static void render(void)
{
    compose();
    render_clock();      /* fills row 7 and flushes it */
    flush();
}

/* ---- the page turn -------------------------------------------------------------------------
 * The body slides the way you turned, so the eye is told the direction rather than having to
 * diff two screens. The header and the clock hold still on purpose: row 0 carries the page dots,
 * and freezing them means the destination is announced the instant you turn, while the content
 * is still on its way in. Holding two rows still also keeps the cost down.
 *
 * BUDGET: 2 intermediate frames x 6 body pages x ~3 ms = ~36 ms of bus time, on top of the ~25 ms
 * repaint a page turn costs anyway. Around 60 ms end to end — under the ~100 ms where a control
 * starts to feel laggy, and nothing else on the shared bus ever waits longer than one page write. */
#define SLIDE_STEPS 2
#define BODY_P0     1           /* first body page (row 0 is the header)   */
#define BODY_N      6           /* ... through row 6; row 7 is the clock   */

/* The outgoing body. 768 bytes of static RAM, which buys the only thing that cannot be
 * recomputed: what was on the glass a moment ago. */
static uint8_t s_out[BODY_N * W];
static int64_t s_last_turn_us;

static void slide(int dir)
{
    for (int s = 1; s <= SLIDE_STEPS; s++) {
        const int off = s * W / (SLIDE_STEPS + 1);
        for (int i = 0; i < BODY_N; i++) {
            const uint8_t *o = s_out + i * W;
            const uint8_t *n = s_fb + (BODY_P0 + i) * W;
            uint8_t l[W];
            if (dir > 0) {                                  /* the new page enters from the right */
                memcpy(l, o + off, W - off);
                memcpy(l + W - off, n, off);
            } else {
                memcpy(l, n + W - off, off);
                memcpy(l + off, o, W - off);
            }
            flush_buf(BODY_P0 + i, l);
        }
    }
}

/* A spun wheel delivers detents faster than a slide can play, and every one of them would queue
 * ~36 ms inside the esp_timer task that the scroll poll, the ENV cycle and this display all share.
 * So the slide is for a DELIBERATE turn: detents closer together than this just repaint, which is
 * what a fast spin should look like anyway. The display never gets slower the harder you turn it. */
#define SLIDE_MIN_GAP_US 250000

static void show_page(int page, int dir)
{
    s_dwell_ticks = 0;
    if (page == s_page) { render(); return; }

    const int64_t now = esp_timer_get_time();
    const bool animate = (now - s_last_turn_us) > SLIDE_MIN_GAP_US;
    s_last_turn_us = now;

    if (animate) memcpy(s_out, s_fb + BODY_P0 * W, sizeof(s_out));
    s_page = page;
    forget_values();
    compose();
    if (animate) slide(dir);
    render_clock();
    flush();
}

/* Input-driven paging (the Scroll unit). Resets the dwell so a deliberate turn is never
 * immediately overridden by the carousel — nothing is more annoying than a screen that moves on
 * while you are reading the page you just chose. */
void zn_oled_page_step(int delta)
{
    if (!s_dev || !delta) return;
    int n = (s_page + delta) % NPAGES;
    if (n < 0) n += NPAGES;                /* C's % keeps the sign; wrap backwards properly */
    /* The slide follows the TURN, not the index: stepping forward off the last page wraps to the
     * first, and sliding backwards there would say the wheel went the other way. */
    PAINT_LOCK();
    show_page(n, delta > 0 ? +1 : -1);
    PAINT_UNLOCK();
}

void zn_oled_page_home(void)
{
    if (!s_dev) return;
    PAINT_LOCK();
    show_page(PAGE_PUMP, -1);              /* home is index 0, so home is always "back" */
    PAINT_UNLOCK();
}

void zn_oled_toast(const char *msg)
{
    if (!s_dev || !msg) return;
    PAINT_LOCK();
    snprintf(s_toast, sizeof(s_toast), "%s", msg);
    s_toast_ticks = TOAST_TICKS;
    toast_draw();
    flush_page(TOAST_ROW);   /* one page: the answer is on the glass before the next repaint */
    PAINT_UNLOCK();
}

/* Deliberately NOT under the paint lock, even though everything it ends in draws: an action reaches
 * the pump and the Wi-Fi window, and holding a lock across those would put this file's lock ahead
 * of the pump's and the Zigbee stack's in the ordering — the inversion pump_control's header spends
 * a paragraph avoiding. It does not need to: each repaint the action provokes takes the lock on its
 * own, and they still land in the order the action made them, because they are all on this task. */
bool zn_oled_action(void)
{
    if (!s_dev) return false;
    const zn_page_t *p = &PAGES_TBL[s_page];
    /* Toast even when there is nothing to do. A press that produces no reaction at all reads as a
     * broken button, and the next thing tried is a harder press on the pump control. */
    if (!p->action) { zn_oled_toast("nothing here"); return false; }
    return p->action();
}

/* 100 ms heartbeat: clock every tick, full repaint every second, page turn on dwell. */
static void tick_locked(void)
{
    static int sub;
    s_ticks++;

    /* Taking a toast down is the one repaint it costs; putting it up was a single page write. */
    if (s_toast_ticks && --s_toast_ticks == 0) { render(); return; }

    /* While the pump is running the pump page IS the page: pin to it and stop the carousel, so a
     * glance during a run always lands on the live timer and the moving bar — never on "heap free"
     * while water is going somewhere. The dwell is held at zero so the rotation resumes cleanly
     * from a full interval once the pump stops. */
    const bool pumping = zn_pump_is_on();
    if (pumping) {
        if (s_page != PAGE_PUMP) { sub = 0; show_page(PAGE_PUMP, -1); }
        s_dwell_ticks = 0;
    } else if (!s_autopage) {
        s_dwell_ticks = 0;                 /* carousel off — the wheel drives the pages */
    } else if (++s_dwell_ticks >= CONFIG_ZIGNODE_OLED_PAGE_SECONDS * 10) {
        sub = 0;
        show_page((s_page + 1) % NPAGES, +1);
        return;
    }

    if (++sub >= 10) { sub = 0; s_alive++; render(); return; }

    render_clock();
    /* Animate the pump bar between full repaints: one extra 128-byte page (~3 ms) rather than the
     * whole framebuffer (~25 ms), so a moving bar costs almost nothing on a bus the RTC shares.
     * A toast owns this row while it is up, and outranks the bar — it is the answer to something
     * the user just did, and it is gone in two seconds. */
    if (pumping && s_page == PAGE_PUMP && !s_toast_ticks) {
        const unsigned el = zn_pump_elapsed_s(), left = zn_pump_remaining_s(), tot = el + left;
        bar(4, tot ? (int)(el * 100u / tot) : 0, ++s_phase);
        flush_page(4);
    }
}

/* Never WAIT for the lock here. This callback shares the esp_timer task with the Scroll poll, the
 * ENV cycle and the pump's max-runtime cutoff, so blocking it out for someone else's ~60 ms page
 * turn would hold all three up. A tick that finds another task already painting has nothing to add
 * — the frame it would have drawn is the frame being drawn — and the next one is 100 ms away. */
static void tick(void *arg)
{
    (void)arg;
    if (!s_dev) return;
    if (xSemaphoreTakeRecursive(s_paint, 0) != pdTRUE) return;
    tick_locked();
    PAINT_UNLOCK();
}

/* A state change is more interesting than whatever page is showing — jump to Home and restart
 * the dwell so the pump/automation change is actually seen.
 *
 * This one must not WAIT either, and for a sharper reason than the tick's. One of its callers is
 * the Zigbee stack task, which runs the On/Off write handler with the stack lock held — while a
 * repaint already in flight on another task may be sitting in compose() -> page_zigbee() ->
 * zn_zigbee_linkinfo(), waiting for that same stack lock. Blocking here is what would close the
 * cycle, and it would close it with the pump in whatever state the write just left it. Giving up
 * costs a jump-home that had a repaint happening anyway, and the tick re-pins to this page within
 * 100 ms for the whole of a run. */
static void oled_on_event(const zn_event_t *ev)
{
    (void)ev;
    if (!s_dev) return;
    if (xSemaphoreTakeRecursive(s_paint, 0) != pdTRUE) return;
    show_page(PAGE_PUMP, -1);
    PAINT_UNLOCK();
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
    PAINT_LOCK();
    s_flip = flipped;
    apply_flip();
    render();                                    /* redraw so it is visible without a reboot */
    PAINT_UNLOCK();                              /* dropped before the commit: an NVS erase is tens
                                                  * of ms of flash, and no pixel is waiting on it */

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

    /* Before s_dev, because s_dev is what opens the door: button.c registers earlier and its task
     * is already running, so a tap taken here would broadcast into oled_on_event() the instant the
     * handle exists. */
    s_paint = xSemaphoreCreateRecursiveMutex();
    if (!s_paint) return ESP_ERR_NO_MEM;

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

    PAINT_LOCK();
    for (size_t i = 0; i < sizeof(INIT); i++) cmd(INIT[i]);
    apply_flip();
    render();                                            /* first frame */
    PAINT_UNLOCK();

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
void      zn_oled_toast(const char *msg) { (void)msg; }
bool      zn_oled_action(void)           { return false; }

#endif /* CONFIG_ZIGNODE_ENABLE_OLED && BOARD_HAS_OLED */
