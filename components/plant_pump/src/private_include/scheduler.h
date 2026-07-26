/*
 * scheduler.h — interval-based auto-watering, gated by moisture + all pump safety.
 *
 * No RTC on the device, so this is INTERVAL based: when enabled, every interval_s
 * it runs the pump for duration_s IF moisture < dry_threshold (hysteresis to
 * wet_threshold). Wall-clock (time-of-day) scheduling is delegated to Home Assistant
 * — see docs/home-assistant/. All runs go through pp_pump_run_for() and inherit the
 * max-runtime, min-off cooldown and dry-run gate.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t pp_scheduler_init(void);

/* Bound to the "Auto-water" Zigbee endpoint (EP11) and the button double-click. */
void pp_scheduler_set_enabled(bool en);
bool pp_scheduler_is_enabled(void);

void pp_scheduler_set_interval_s(uint32_t s);
void pp_scheduler_set_duration_s(uint16_t s);
void pp_scheduler_set_thresholds(uint8_t dry_pct, uint8_t wet_pct);

/* Optional callback so the LED can show "auto-wait" vs "watering". */
typedef void (*scheduler_state_cb_t)(bool watering);
void pp_scheduler_register_state_cb(scheduler_state_cb_t cb);
