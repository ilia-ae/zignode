/*
 * board.h — early, board-specific hardware bring-up that must run before the radio.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "esp_err.h"

/* Call FIRST in app_main(), before the Zigbee stack starts.
 * XIAO ESP32-C6: powers the on-board RF switch (GPIO3 LOW) and selects the
 *   ceramic antenna (GPIO14 LOW) — mandatory or 802.15.4 loses ~30 dB.
 * M5NanoH2: no-op (no RF switch). */
esp_err_t pp_board_early_init(void);
