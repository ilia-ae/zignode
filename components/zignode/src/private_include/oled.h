/*
 * oled.h — the little that the rest of the firmware needs from the status display.
 *
 * The panel is otherwise self-contained (it pulls what it shows), so this exposes only the two
 * things it cannot know on its own: a user PREFERENCE — which way up it is — and INPUT, because
 * the display has no buttons and the input device has no screen.
 *
 * Mounting the Expansion Base upside-down is normal — the board may sit above or below the
 * enclosure opening — and reflashing to turn the picture around would be absurd, so the flip is a
 * runtime setting.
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
 * device — the Scroll unit — so a deliberate turn is never fought by the carousel moving on.
 *
 * The turn is animated (the body slides the way you turned), but only when turns arrive far
 * enough apart to see: a spun wheel delivers detents faster than a slide can play, so a fast spin
 * degrades to a plain repaint rather than queueing animation inside the shared timer task. That
 * is a deliberate property of this call — it never gets slower the harder you turn. */
void zn_oled_page_step(int delta);

/* Jump to the Pump page: the one worth looking at when something just happened. */
void zn_oled_page_home(void);

/* Auto-advance through the pages on a timer. Off by default: once there is a wheel to turn, a
 * carousel that moves on its own is a nuisance rather than a feature. Persisted in NVS. */
bool      zn_oled_autopage(void);
esp_err_t zn_oled_set_autopage(bool on);

/* Show `msg` across the middle of the screen for about two seconds, then let the page come back.
 *
 * This exists because the input device has no display of its own. The wheel can start a dose or
 * open a Wi-Fi window, and without an acknowledgement the only evidence that a click landed is the
 * pump itself, seconds later — or nothing at all when the click was REFUSED, which is exactly the
 * case a user needs told. So the refusals get a toast too, not only the successes.
 *
 * The overlay is one inverted text row rather than a full-screen card, because a card would hide
 * the very page the message is answering for and would cost a whole 25 ms repaint to put up and
 * another to take down; one row is a single 128-byte write each way.
 *
 * Truncated to the 21-character line width. NULL and over-long strings are handled, not rejected —
 * a status message is never worth an error path. */
void zn_oled_toast(const char *msg);

/* Do whatever the CURRENTLY VISIBLE page's context action is; returns whether anything happened.
 *
 * The action belongs to the page, not to the input device, for two reasons. The wheel does not
 * know what is on screen, so a meaning hard-coded in the wheel driver would have to be edited
 * every time a page is added or reordered — and half the useful actions (open the Wi-Fi window,
 * ask the coordinator for the time) only make sense while you are looking at the page that shows
 * the result.
 *
 * It returns bool rather than esp_err_t because the caller has exactly one decision to make: did
 * the press get consumed here, or should it fall through to some other meaning. WHY it failed is
 * reported on the display itself, where the person who pressed is already looking.
 *
 * Pages with nothing to do return false; so do pages whose action is declared but not yet
 * implementable, which say so on screen instead of silently doing nothing.
 *
 * Actions are user-initiated and go through the same choke-points as every other path
 * (zn_pump_run_for() for a dose, zn_wifi_open() for the window), so a press can never pump dry or
 * outrun the OTA inhibit. The min-off cooldown is the deliberate exception: a human dose passes it
 * by exactly like the ON button, because that guard exists to keep the ENGINE from rapid-cycling
 * the relay, not to make a person wait. Nothing downstream therefore rate-limits a repeating
 * press — a wheel button that sticks or gets jabbed cycles the motor as fast as it is pressed, so
 * any throttle for that has to live in the input driver. */
bool zn_oled_action(void);
