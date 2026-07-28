/*
 * sys_health.h — the numbers that answer "is this thing healthy or about to fall over".
 *
 * Deliberately non-blocking: every value here is a register read or a counter already kept by
 * the RTOS. The HTTP status handler calls this on every poll, so anything that waited on a
 * lock or a conversion would turn the diagnostics page into the thing that causes the fault.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Installs the on-die temperature sensor. Safe to skip — everything else still reports. */
esp_err_t zn_health_init(void);

/* Chip temperature in tenths of a degree C. Returns false if the sensor is unavailable. */
bool zn_health_temp_dc(int16_t *deci_celsius);

/* Percentage of time the CPU spent NOT idle, averaged over the run-time counters. 255 when
 * run-time stats are not compiled in. */
uint8_t zn_health_cpu_pct(void);

/* Heap: total, free, minimum ever free, and the largest single allocatable block — the last
 * one is what tells fragmentation apart from genuine exhaustion. */
void zn_health_heap(uint32_t *total, uint32_t *free_b, uint32_t *min_free, uint32_t *largest);
