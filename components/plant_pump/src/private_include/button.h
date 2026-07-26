/*
 * button.h — BOOT/user button on GPIO9 (active-LOW, external pull-up).
 *   single short press -> toggle pump ON/OFF (persistent; pp_pump_set)
 *   double press       -> toggle auto-water (pp_scheduler_set_enabled)
 *   long press (>=3 s)  -> factory reset: Zigbee network leave + erase zb_storage + reboot
 * Debounced via GPIO ISR -> queue -> handler task.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "esp_err.h"

esp_err_t pp_button_init(void);
