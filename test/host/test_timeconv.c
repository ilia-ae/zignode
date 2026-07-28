/*
 * test_timeconv.c — host unit test for pp_ymd_to_unix (the PCF8563 RTC date math). Plain cc, no
 * ESP-IDF. Run via test/host/run.sh.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "pp_timeconv.h"
#include <stdio.h>
#include <stdint.h>

static int fails;

static void chk(const char *name, int64_t got, int64_t want)
{
    if (got != want) { printf("  FAIL %s: got %lld, want %lld\n", name, (long long)got, (long long)want); fails++; }
    else             { printf("  ok   %s = %lld\n", name, (long long)got); }
}

int main(void)
{
    chk("epoch 1970-01-01",       pp_ymd_to_unix(1970, 1, 1, 0, 0, 0),      0);
    chk("2000-01-01 (ZB epoch)",  pp_ymd_to_unix(2000, 1, 1, 0, 0, 0),      946684800);
    chk("2024-01-01 (threshold)", pp_ymd_to_unix(2024, 1, 1, 0, 0, 0),      1704067200);
    chk("2024-02-29 (leap day)",  pp_ymd_to_unix(2024, 2, 29, 0, 0, 0),     1709164800);
    chk("2026-07-28 12:34:56",    pp_ymd_to_unix(2026, 7, 28, 12, 34, 56),  1785242096);
    printf(fails ? "\n  %d test(s) failed\n" : "\n  all passed\n", fails);
    return fails ? 1 : 0;
}
