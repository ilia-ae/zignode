/*
 * rtc.c — PCF8563 battery-backed real-time clock (Seeed XIAO Expansion Base) as a THIRD time
 * source. Read once at boot (before the network) to seed the wall clock; written back by
 * time_source whenever it adopts a better SNTP/Zigbee time (pp_rtc_write, the strong override of
 * the weak default in time_source.c). Stores UTC, so it is timezone-independent.
 *
 * The PCF8563 is a handful of BCD registers over I2C — a clean-room driver, no external dep.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "pp_module.h"
#include "pp_internal.h"
#include "board_pins.h"        /* BOARD_HAS_RTC must be visible BEFORE the gate below */

#if CONFIG_PLANT_PUMP_ENABLE_RTC && defined(BOARD_HAS_RTC)

#include "board.h"
#include "i2c_bus.h"
#include "time_source.h"
#include "esp_log.h"
#include <time.h>

static const char *TAG = "rtc";

#define REG_TIME   0x02        /* VL_seconds .. Years is a 7-byte block starting here */
#define VL_FLAG    0x80        /* bit7 of VL_seconds: set = clock integrity NOT guaranteed */

static i2c_master_dev_handle_t s_dev;

static inline int bcd2dec(uint8_t b) { return (b >> 4) * 10 + (b & 0x0F); }
static inline uint8_t dec2bcd(int d)  { return (uint8_t)(((d / 10) << 4) | (d % 10)); }

/* Days-from-epoch to Unix seconds for a UTC calendar date — avoids timegm() (not in newlib). */
static int64_t ymd_to_unix(int year, int mon, int day, int hh, int mm, int ss)
{
    static const int cum[] = {0,31,59,90,120,151,181,212,243,273,304,334};
    int64_t days = (int64_t)(year - 1970) * 365 + (year - 1969) / 4
                 - (year - 1901) / 100 + (year - 1601) / 400;
    days += cum[mon - 1] + (day - 1);
    if (mon > 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) days += 1;
    return days * 86400 + (int64_t)hh * 3600 + mm * 60 + ss;
}

static esp_err_t dev_open(void)
{
    if (s_dev) return ESP_OK;
    i2c_master_bus_handle_t bus = pp_i2c_bus();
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

    if (b[0] & VL_FLAG) { ESP_LOGW(TAG, "clock integrity lost (VL set) — battery dead/absent?"); }

    int sec  = bcd2dec(b[0] & 0x7F);
    int min  = bcd2dec(b[1] & 0x7F);
    int hour = bcd2dec(b[2] & 0x3F);
    int day  = bcd2dec(b[3] & 0x3F);
    int mon  = bcd2dec(b[5] & 0x1F);              /* b[4]=weekday (ignored); b[5] bit7=century */
    int year = 2000 + bcd2dec(b[6]) + ((b[5] & 0x80) ? 100 : 0);

    int64_t unix_s = ymd_to_unix(year, mon, day, hour, min, sec);
    ESP_LOGI(TAG, "PCF8563 read: %04d-%02d-%02d %02d:%02d:%02d UTC (unix %lld)",
             year, mon, day, hour, min, sec, (long long)unix_s);
    pp_time_from_rtc((uint32_t)unix_s);           /* lowest precedence; adopt() vets plausibility */
    return ESP_OK;
}

/* Strong override of time_source.c's weak no-op: persist a good UTC time to the coin cell. */
void pp_rtc_write(uint32_t unix_s)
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
        dec2bcd(g.tm_mon + 1) | ((g.tm_year >= 100) ? 0x80 : 0),  /* month + century bit */
        dec2bcd((g.tm_year + 1900) % 100),
    };
    esp_err_t e = i2c_master_transmit(s_dev, tx, sizeof(tx), 200);
    if (e != ESP_OK) ESP_LOGW(TAG, "write failed: %s", esp_err_to_name(e));
    else ESP_LOGD(TAG, "RTC set to %04d-%02d-%02d %02d:%02d:%02d UTC",
                  g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
}

const pp_module_t pp_mod_rtc = { .name = "rtc", .init = rtc_init };

#endif /* CONFIG_PLANT_PUMP_ENABLE_RTC && BOARD_HAS_RTC */
