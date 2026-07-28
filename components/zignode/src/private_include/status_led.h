/*
 * status_led.h — on-board WS2812 (single pixel) + blue activity LED.
 *   RGB power-enable = GPIO10 (drive HIGH to power the pixel), data = GPIO11.
 *   Blue LED = GPIO4 (active-HIGH).
 * Uses the managed `led_strip` component (RMT backend).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    LED_STATE_BOOT,          /* white pulse   — powering up            */
    LED_STATE_JOINING,       /* blue blink    — commissioning to Zigbee */
    LED_STATE_JOINED_IDLE,   /* dim green     — on network, pump off    */
    LED_STATE_PUMPING,       /* solid cyan    — pump running            */
    LED_STATE_AUTO_WAIT,     /* dim teal      — auto-water armed, idle   */
    LED_STATE_DRYRUN,        /* amber         — start blocked / sensor fault */
    LED_STATE_ERROR,         /* red blink     — fault                    */
    LED_STATE_IDENTIFY,      /* fast white    — Zigbee Identify          */
    LED_STATE_CONFIG,        /* magenta       — factory-reset / config    */
} led_state_t;

esp_err_t zn_status_led_init(void);         /* powers the pixel + starts the animation task */
void zn_status_led_set(led_state_t s);      /* latch a state (animation task renders it)     */
void zn_status_led_blue(bool on);           /* on-board blue LED (brief activity flashes)     */
void zn_status_led_blue_flash(void);        /* one short blue blink (Zigbee command received)  */
