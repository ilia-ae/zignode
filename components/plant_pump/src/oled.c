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
#include "pp_module.h"
#include "pp_internal.h"
#include "board_pins.h"        /* BOARD_HAS_OLED must be visible BEFORE the gate below */

#if CONFIG_PLANT_PUMP_ENABLE_OLED && defined(BOARD_HAS_OLED)

#include "board.h"
#include "i2c_bus.h"
#include "pump_control.h"
#include "watering_engine.h"
#include "zigbee_device.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>
#include <time.h>
#if CONFIG_PLANT_PUMP_ENABLE_WIFI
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

static void flush(void)
{
    for (int p = 0; p < PAGES; p++) {
        cmd(0xB0 + p); cmd(0x00); cmd(0x10);            /* page p, column 0 */
        uint8_t line[1 + W]; line[0] = 0x40;            /* Co=0, D/C=1 -> data */
        memcpy(line + 1, s_fb + p * W, W);
        i2c_master_transmit(s_dev, line, sizeof(line), 100);
    }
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

static void render(void)
{
    memset(s_fb, 0, sizeof(s_fb));
    char l[24];

    /* Row 0: pump state + live timer */
    if (pp_pump_is_on()) {
        unsigned el = pp_pump_elapsed_s(), left = pp_pump_remaining_s();
        snprintf(l, sizeof(l), "PUMP %02u:%02u  -%us", el / 60, el % 60, left);
    } else {
        snprintf(l, sizeof(l), "Pump: off%s", pp_we_is_enabled() ? " (auto)" : "");
    }
    text(0, 0, l);

    /* Row 1: soil moisture */
    uint8_t age; pp_msrc_t src;
    int m = pp_we_effective_moisture(&age, &src);
    if (m < 0) snprintf(l, sizeof(l), "Soil: --");
    else       snprintf(l, sizeof(l), "Soil: %d%%", m);
    text(0, 1, l);

    /* Row 2: Zigbee */
    if (pp_zigbee_is_joined()) {
        uint16_t pan = 0, sh = 0; uint8_t ch = 0; uint32_t poll = 0;
        pp_zigbee_netinfo(&pan, &sh, &ch, &poll);
        snprintf(l, sizeof(l), "Zigbee ch%u PAN%04x", ch, pan);
    } else {
        snprintf(l, sizeof(l), "Zigbee: joining");
    }
    text(0, 2, l);

#if CONFIG_PLANT_PUMP_ENABLE_WIFI
    /* Row 3: Wi-Fi / IP */
    uint32_t ip = pp_wifi_ip4();
    if (ip) snprintf(l, sizeof(l), "IP %u.%u.%u.%u",
                     (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
                     (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF));
    else    snprintf(l, sizeof(l), "Wi-Fi: down");
    text(0, 3, l);
    /* Row 4: mDNS name to reach the panel */
    snprintf(l, sizeof(l), "%s.local", CONFIG_PLANT_PUMP_MDNS_HOST);
    text(0, 4, l);
#endif

    /* Row 7: local clock, if we have one */
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year >= 124) { strftime(l, sizeof(l), "%Y-%m-%d %H:%M", &t); text(0, 7, l); }

    flush();
}

static void tick(void *arg) { (void)arg; render(); }

static void oled_on_event(const pp_event_t *ev) { (void)ev; if (s_dev) render(); }

static const uint8_t INIT[] = {
    0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
    0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6, 0xAF,
};

static esp_err_t oled_init(void)
{
    i2c_master_bus_handle_t bus = pp_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = OLED_I2C_ADDR,
        .scl_speed_hz    = 400000,
    };
    esp_err_t e = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (e != ESP_OK) { ESP_LOGW(TAG, "SSD1306 not reachable: %s", esp_err_to_name(e)); s_dev = NULL; return e; }

    for (size_t i = 0; i < sizeof(INIT); i++) cmd(INIT[i]);
    render();                                            /* first frame */

    const esp_timer_create_args_t a = { .callback = tick, .name = "oled" };
    esp_timer_create(&a, &s_tick);
    esp_timer_start_periodic(s_tick, 1000000ULL);        /* 1 s: keeps the run timer live */
    ESP_LOGI(TAG, "SSD1306 up @0x%02x", OLED_I2C_ADDR);
    return ESP_OK;
}

const pp_module_t pp_mod_oled = { .name = "oled", .init = oled_init, .on_event = oled_on_event };

#endif /* CONFIG_PLANT_PUMP_ENABLE_OLED && BOARD_HAS_OLED */
