/*
 * rtc.c — PCF8563 battery-backed real-time clock (Seeed XIAO Expansion Base) as a THIRD time
 * source. Read once at boot (before the network) to seed the wall clock; written back by
 * time_source whenever it adopts a better SNTP/Zigbee time (zn_rtc_write, the strong override of
 * the weak default in time_source.c). Stores UTC, so it is timezone-independent.
 *
 * The PCF8563 is a handful of BCD registers over I2C — a clean-room driver, no external dep.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_internal.h"
#include "board_pins.h"        /* BOARD_HAS_RTC must be visible BEFORE the gate below */

#if CONFIG_ZIGNODE_ENABLE_RTC && defined(BOARD_HAS_RTC)

#include "board.h"
#include "i2c_bus.h"
#include "time_source.h"
#include "zn_timeconv.h"
#include "esp_log.h"
#include <time.h>

static const char *TAG = "rtc";

#define REG_TIME   0x02        /* VL_seconds .. Years is a 7-byte block starting here */
#define VL_FLAG    0x80        /* bit7 of VL_seconds: set = clock integrity NOT guaranteed */

static i2c_master_dev_handle_t s_dev;

/* What the coin cell is doing, which is otherwise only visible as a log line at boot — and the one
 * question somebody who has just fitted a battery actually asks. Set on every read/write, because
 * VL is cleared by a write and a cell that has since died only shows up on the next cold start. */
static zn_rtc_state_t s_state = ZN_RTC_ABSENT;

zn_rtc_state_t zn_rtc_state(void) { return s_state; }

static inline int bcd2dec(uint8_t b) { return (b >> 4) * 10 + (b & 0x0F); }
static inline uint8_t dec2bcd(int d)  { return (uint8_t)(((d / 10) << 4) | (d % 10)); }

/* zn_ymd_to_unix() (zn_timeconv.h) turns the RTC's UTC calendar date into Unix seconds — pure,
 * host-tested, and avoids timegm() (not in newlib). */

static esp_err_t dev_open(void)
{
    if (s_dev) return ESP_OK;
    i2c_master_bus_handle_t bus = zn_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = RTC_I2C_ADDR,
        .scl_speed_hz     = 100000,
    };
    return i2c_master_bus_add_device(bus, &dc, &s_dev);
}

static esp_err_t rtc_init(void)
{
    esp_err_t e = dev_open();
    if (e != ESP_OK) { ESP_LOGW(TAG, "PCF8563 not reachable: %s", esp_err_to_name(e)); return e; }

    uint8_t reg = REG_TIME, b[7];
    e = i2c_master_transmit_receive(s_dev, &reg, 1, b, sizeof(b), 200);
    if (e != ESP_OK) { ESP_LOGW(TAG, "read failed: %s", esp_err_to_name(e)); return e; }

    int sec  = bcd2dec(b[0] & 0x7F);
    int min  = bcd2dec(b[1] & 0x7F);
    int hour = bcd2dec(b[2] & 0x3F);
    int day  = bcd2dec(b[3] & 0x3F);
    int mon  = bcd2dec(b[5] & 0x1F);              /* b[4]=weekday (ignored); b[5] bit7=century */
    /* The century bit is deliberately IGNORED (and written as 0 — see zn_rtc_write). Its polarity
     * is documented inconsistently across PCF8563 datasheets and clones, and getting it backwards
     * costs exactly 100 years: this firmware previously wrote the bit for any year >= 2000 while
     * reading it as "+100", so a correct 2026 round-tripped as 2126 (caught on real hardware).
     * A watering controller only ever lives in 2000..2099, so YY alone is unambiguous and enough. */
    int year = 2000 + bcd2dec(b[6]);

    /* The chip TELLS us when its contents are untrustworthy — believe it. With a dead or absent
     * coin cell the PCF8563 sets VL and its registers hold whatever survived the brown-out, which
     * decodes to impossible dates (a real board handed us "2081-12-32"). Adopting that would set
     * the clock decades into the future, and every time-of-day rule, daily budget rollover and log
     * timestamp downstream would be wrong — so refuse rather than seed garbage. A later Zigbee or
     * SNTP sync calls zn_rtc_write(), which clears VL and makes the RTC useful again. */
    if (b[0] & VL_FLAG) {
        s_state = ZN_RTC_LOST;
        ESP_LOGW(TAG, "clock integrity lost (VL set, read %04d-%02d-%02d %02d:%02d:%02d) — "
                      "battery dead/absent; NOT seeding the clock", year, mon, day, hour, min, sec);
        return ESP_ERR_INVALID_STATE;
    }
    /* VL clear means the chip has been powered CONTINUOUSLY since it was last set — which, across a
     * mains outage, is exactly the proof that the coin cell is doing its job. */
    s_state = ZN_RTC_HOLDING;

    /* BCD from a flaky read can also be out of range without VL being set. zn_ymd_to_unix() does
     * pure arithmetic and would happily convert day 32, so range-check before trusting it. */
    if (mon < 1 || mon > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 59 ||
        year < 2024 || year > 2099) {
        ESP_LOGW(TAG, "implausible RTC date %04d-%02d-%02d %02d:%02d:%02d — ignored",
                 year, mon, day, hour, min, sec);
        return ESP_ERR_INVALID_RESPONSE;
    }

    int64_t unix_s = zn_ymd_to_unix(year, mon, day, hour, min, sec);
    ESP_LOGI(TAG, "PCF8563 read: %04d-%02d-%02d %02d:%02d:%02d UTC (unix %lld)",
             year, mon, day, hour, min, sec, (long long)unix_s);
    zn_time_from_rtc((uint32_t)unix_s);           /* lowest precedence; adopt() vets plausibility */
    return ESP_OK;
}

/* Strong override of time_source.c's weak no-op: persist a good UTC time to the coin cell. */
void zn_rtc_write(uint32_t unix_s)
{
    if (dev_open() != ESP_OK) return;
    time_t t = (time_t)unix_s;
    struct tm g;
    gmtime_r(&t, &g);                             /* UTC breakdown */

    uint8_t tx[8] = {
        REG_TIME,
        dec2bcd(g.tm_sec),                        /* clears VL */
        dec2bcd(g.tm_min),
        dec2bcd(g.tm_hour),
        dec2bcd(g.tm_mday),
        dec2bcd((g.tm_wday + 6) % 7),             /* PCF weekday 0-6; value is not used on read */
        dec2bcd(g.tm_mon + 1),                    /* month; century bit left 0 — see the read path */
        dec2bcd((g.tm_year + 1900) % 100),
    };
    esp_err_t e = i2c_master_transmit(s_dev, tx, sizeof(tx), 200);
    if (e != ESP_OK) ESP_LOGW(TAG, "write failed: %s", esp_err_to_name(e));
    else ESP_LOGD(TAG, "RTC set to %04d-%02d-%02d %02d:%02d:%02d UTC",
                  g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
}

const zn_module_t zn_mod_rtc = { .name = "rtc", .init = rtc_init };

#endif /* CONFIG_ZIGNODE_ENABLE_RTC && BOARD_HAS_RTC */
