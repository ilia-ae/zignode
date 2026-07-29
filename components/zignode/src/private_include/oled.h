/*
 * oled.h — the little that the rest of the firmware needs from the status display.
 *
 * The panel is otherwise self-contained (it pulls what it shows), so this exposes only the one
 * thing that is a user PREFERENCE rather than state: which way up it is. Mounting the Expansion
 * Base upside-down is normal — the board may sit above or below the enclosure opening — and
 * reflashing to turn the picture around would be absurd, so the flip is a runtime setting.
 *
 * Every entry point is safe to call on a board with no display: the implementations become no-ops
 * when the OLED is not compiled in.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>

/* Is a display actually compiled in AND talking to us? */
bool zn_oled_present(void);

/* 180-degree rotation (the SSD1306's segment-remap + COM-scan-direction pair). Persisted in NVS,
 * applied immediately, and the frame is redrawn so the change is visible without a reboot.
 * Returns ESP_ERR_NOT_SUPPORTED when there is no display. */
esp_err_t zn_oled_set_flip(bool flipped);

/* Current orientation: false = default, true = rotated 180 degrees. */
bool zn_oled_flipped(void);

/* Step the visible page by `delta` (wraps both ways) and restart the dwell. Meant for an input
 * device — the Scroll unit — so a deliberate turn is never fought by the carousel moving on. */
void zn_oled_page_step(int delta);

/* Jump to the Pump page: the one worth looking at when something just happened. */
void zn_oled_page_home(void);

/* Auto-advance through the pages on a timer. Off by default: once there is a wheel to turn, a
 * carousel that moves on its own is a nuisance rather than a feature. Persisted in NVS. */
bool      zn_oled_autopage(void);
esp_err_t zn_oled_set_autopage(bool on);
