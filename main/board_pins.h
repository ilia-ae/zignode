/*
 * board_pins.h — M5Stack NanoH2 (ESP32-H2FH4S) GPIO map.
 *
 * Verified against the official schematic SCH_M5NanoH2_v0.0.3_2025_08_20.
 * This board exposes only two user signal pins on the Grove port (G1, G2);
 * both are consumed by the two pump-drive modes. See docs/DESIGN.md §1.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "driver/gpio.h"
#include "hal/adc_types.h"

/* ---- Grove port (HY2.0-4P): the two user signal pins ---- */
#define PIN_G1              GPIO_NUM_1   /* Grove white  — transistor gate (active-HIGH), ADC1_CH0 */
#define PIN_G2              GPIO_NUM_2   /* Grove yellow — relay IN (active-LOW),         ADC1_CH1 */

/* ---- On-board peripherals ---- */
#define PIN_IR              GPIO_NUM_3   /* IR transmit LED (NEC), optional feature */
#define PIN_BLUE_LED        GPIO_NUM_4   /* Blue status LED, active-HIGH */
#define PIN_BUTTON          GPIO_NUM_9   /* BOOT/user button, active-LOW (external pull-up); hold at USB plug -> download */
#define PIN_RGB_POWER       GPIO_NUM_10  /* WS2812 load-switch enable — drive HIGH to power the pixel */
#define PIN_RGB_DATA        GPIO_NUM_11  /* WS2812 data (single RGB pixel) */

/* ---- Actuator roles (the user's spec) ---- */
#define PUMP_TRANSISTOR_PIN PIN_G1       /* active-HIGH: HIGH = pump ON, LOW = OFF (safe) */
#define PUMP_RELAY_PIN      PIN_G2       /* active-LOW : LOW  = pump ON, HIGH = OFF (safe) */

/* Safe/inactive output levels (park levels used at boot and for the idle mode's pin) */
#define TRANSISTOR_OFF_LEVEL 0           /* FET gate LOW  -> pump off */
#define TRANSISTOR_ON_LEVEL  1
#define RELAY_OFF_LEVEL      1           /* relay IN HIGH -> de-energized -> pump off */
#define RELAY_ON_LEVEL       0

/* ---- Moisture ADC: the Grove pin the *active* mode does NOT drive ---- */
#define MOISTURE_ADC_UNIT      ADC_UNIT_1
#define MOISTURE_ADC_CH_G1     ADC_CHANNEL_0   /* GPIO1 — used when in RELAY mode      */
#define MOISTURE_ADC_CH_G2     ADC_CHANNEL_1   /* GPIO2 — used when in TRANSISTOR mode */
#define MOISTURE_ADC_ATTEN     ADC_ATTEN_DB_12 /* ~0..3.1V full-scale for a 3V3 sensor */
