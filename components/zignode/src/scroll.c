/*
 * scroll.c — M5Stack Unit Scroll (U186) as the display's input device.
 *
 * A hollow-shaft EC10E encoder, a push button and a WS2812C, all behind an STM32F030 that speaks
 * I2C at 0x40 — so it drops onto the same bus the OLED and the RTC already share (SDA/SCL, 3V3,
 * GND) with no pins of its own.
 *
 * Turning the wheel pages the display; pressing it jumps back to the Pump page. That is the whole
 * point of the unit here: with a wheel present, a screen that advances on a timer is a nuisance,
 * so auto-paging defaults OFF (ZIGNODE_OLED_AUTO_PAGE) and this drives the pages instead.
 *
 * Register map and semantics are from M5's own library (m5stack/M5Unit-Scroll), not guessed:
 *   0x10  encoder, int16, absolute      0x20  button, 1 byte, 0x00 = PRESSED (active-LOW)
 *   0x30  RGB, 4 bytes [index,R,G,B]    0x50  encoder INCREMENT since the last read, int16
 *   0xFE  firmware version
 * The increment register is what this uses: it needs no absolute value and cannot wrap.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_internal.h"
#include "board_pins.h"        /* BOARD_HAS_I2C must be visible BEFORE the gate below */

#if CONFIG_ZIGNODE_ENABLE_SCROLL && defined(BOARD_HAS_I2C)

#include "i2c_bus.h"
#include "oled.h"
#include "pump_control.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "scroll";

#define SCROLL_ADDR        0x40
#define REG_ENCODER        0x10
#define REG_BUTTON         0x20
#define REG_RGB            0x30
#define REG_INC_ENCODER    0x50
#define REG_FW_VERSION     0xFE

#define POLL_MS            60      /* a wheel needs to feel immediate; 60 ms is well under that */

static i2c_master_dev_handle_t s_dev;
static esp_timer_handle_t      s_tick;
static int32_t                 s_accum;        /* encoder counts not yet spent on a page turn */
static bool                    s_btn_prev;     /* for edge detection — act on press, not on hold */
static bool                    s_pump_prev;

static esp_err_t rd(uint8_t reg, void *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100);
}

static void led(uint8_t r, uint8_t g, uint8_t b)
{
    /* [index, R, G, B] — the index comes FIRST, which is easy to get backwards when the library
     * API takes a packed 0xRRGGBB. */
    uint8_t tx[5] = { REG_RGB, 0x00, r, g, b };
    i2c_master_transmit(s_dev, tx, sizeof(tx), 100);
}

static void tick(void *arg)
{
    (void)arg;
    if (!s_dev) return;

    /* ---- wheel ---- */
    int16_t inc = 0;
    if (rd(REG_INC_ENCODER, &inc, sizeof(inc)) == ESP_OK && inc != 0) {
        s_accum += inc;
        /* One page per CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP counts. The EC10E gives 12 pulses per
         * revolution; whether the STM32 reports one count per detent or per pulse is a firmware
         * detail, so the divisor is configurable rather than assumed. */
        const int32_t per = CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP > 0
                          ? CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP : 1;
        while (s_accum >= per)  { s_accum -= per; zn_oled_page_step(+1); }
        while (s_accum <= -per) { s_accum += per; zn_oled_page_step(-1); }
    }

    /* ---- button: act on the PRESS edge, so holding it does not spin through pages ---- */
    uint8_t b = 1;
    if (rd(REG_BUTTON, &b, 1) == ESP_OK) {
        const bool pressed = (b == 0x00);          /* active-LOW, per M5's getButtonStatus() */
        if (pressed && !s_btn_prev) zn_oled_page_home();
        s_btn_prev = pressed;
    }

    /* ---- LED mirrors the pump, so the unit is a status light even when nobody is looking at the
     * screen. Written only on CHANGE: this is an I2C write on a bus shared with the display. ---- */
    const bool pumping = zn_pump_is_on();
    if (pumping != s_pump_prev) {
        s_pump_prev = pumping;
        if (pumping) led(0, 60, 0);                /* green, dim — it sits at eye level */
        else         led(0, 0, 8);                 /* barely-there blue = powered, idle */
    }
}

static esp_err_t scroll_init(void)
{
    i2c_master_bus_handle_t bus = zn_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;

    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = SCROLL_ADDR,
        .scl_speed_hz    = 400000,
    };
    esp_err_t e = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (e != ESP_OK) { s_dev = NULL; return e; }

    /* Probe by reading the firmware version: adding a device to the bus does not touch it, so
     * without this a missing unit would be discovered only as silent no-ops later. */
    uint8_t fw = 0;
    if (rd(REG_FW_VERSION, &fw, 1) != ESP_OK) {
        ESP_LOGW(TAG, "no Unit Scroll at 0x%02x — skipping", SCROLL_ADDR);
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    int16_t discard = 0;
    rd(REG_INC_ENCODER, &discard, sizeof(discard));   /* clear counts accrued before we booted */
    led(0, 0, 8);

    const esp_timer_create_args_t a = { .callback = tick, .name = "scroll" };
    esp_timer_create(&a, &s_tick);
    esp_timer_start_periodic(s_tick, POLL_MS * 1000ULL);
    ESP_LOGI(TAG, "Unit Scroll up @0x%02x (fw %u), %d counts per page", SCROLL_ADDR, fw,
             CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP);
    return ESP_OK;
}

const zn_module_t zn_mod_scroll = { .name = "scroll", .init = scroll_init };

#endif /* CONFIG_ZIGNODE_ENABLE_SCROLL && BOARD_HAS_I2C */
