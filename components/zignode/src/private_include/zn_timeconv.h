/*
 * zn_timeconv.h — pure UTC calendar<->Unix conversion (no libc TZ), so it is unit-testable on the
 * host. Used by the PCF8563 RTC read path (rtc.c); tested by test/host/test_timeconv.c.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include <stdint.h>

/* UTC calendar date -> Unix seconds. year is full (e.g. 2026), mon 1-12, day 1-31. */
static inline int64_t zn_ymd_to_unix(int year, int mon, int day, int hh, int mm, int ss)
{
    static const int cum[] = {0,31,59,90,120,151,181,212,243,273,304,334};
    int64_t days = (int64_t)(year - 1970) * 365 + (year - 1969) / 4
                 - (year - 1901) / 100 + (year - 1601) / 400;
    days += cum[mon - 1] + (day - 1);
    if (mon > 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) days += 1;
    return days * 86400 + (int64_t)hh * 3600 + mm * 60 + ss;
}
