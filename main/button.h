/*
 * button.h — BOOT/user button on GPIO9 (active-LOW, external pull-up).
 *   short press        -> water for BUTTON_PUMP_PULSE_S seconds (pump_run_for), or cancel if running
 *   double press       -> toggle auto-water (scheduler_set_enabled)
 *   long press (>=3 s)  -> factory reset: Zigbee network leave + erase zb_storage + reboot
 * Debounced via GPIO ISR -> queue -> handler task.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "esp_err.h"

esp_err_t button_init(void);
