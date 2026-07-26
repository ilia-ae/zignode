/*
 * board_pins.h — per-board GPIO map, selected by the build target:
 *   - esp32h2  -> M5Stack NanoH2   (SCH_M5NanoH2_v0.0.3_2025_08_20)
 *   - esp32c6  -> Seeed Studio XIAO ESP32-C6
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "driver/gpio.h"
#include "hal/adc_types.h"

#if CONFIG_IDF_TARGET_ESP32C6
/* ======================= Seeed Studio XIAO ESP32-C6 =======================
 * Pad->GPIO verified from the Seeed wiki. Pump on D9/D10 (both plain GPIO,
 * NON-strapping -> safe to drive as outputs from boot). No on-board WS2812 /
 * blue LED / IR LED on this board — one user LED only. The 2.4 GHz RF switch
 * MUST be initialized in firmware (see board.c) or Zigbee is crippled. */
#define BOARD_NAME          "XIAO-ESP32C6"

#define PIN_G1              GPIO_NUM_20  /* D9  — transistor gate (active-HIGH) */
#define PIN_G2              GPIO_NUM_18  /* D10 — relay IN (active-LOW)         */
#define PIN_BUTTON          GPIO_NUM_9   /* BOOT/user button, active-LOW (strapping; hold at reset -> download) */

/* Single on-board user LED (monochrome) used as the status indicator. */
#define PIN_STATUS_LED      GPIO_NUM_15  /* on-board user LED, ACTIVE-LOW (write 0 = ON) */
#define STATUS_LED_ACTIVE_LOW 1
#define BOARD_STATUS_LED_SIMPLE 1        /* single GPIO LED, not a WS2812 */

/* RF switch / antenna control — MANDATORY, see board.c. Not broken out to pads;
 * ESP-IDF does NOT auto-drive them (only the Arduino core does). Leaving GPIO3
 * un-driven costs ~30 dB and makes Zigbee flaky/unjoinable. */
#define BOARD_HAS_RF_SWITCH 1
#define PIN_RF_SWITCH_PWR   GPIO_NUM_3   /* LOW = FM8625H RF switch powered ON  */
#define PIN_RF_ANT_SEL      GPIO_NUM_14  /* LOW = on-board ceramic, HIGH = u.FL */

#else /* ======================= M5Stack NanoH2 (ESP32-H2) ======================= */
#define BOARD_NAME          "M5NanoH2"

/* ---- Grove port (HY2.0-4P): the two user signal pins ---- */
#define PIN_G1              GPIO_NUM_1   /* Grove white  — transistor gate (active-HIGH), ADC1_CH0 */
#define PIN_G2              GPIO_NUM_2   /* Grove yellow — relay IN (active-LOW),         ADC1_CH1 */

/* ---- On-board peripherals ---- */
#define PIN_IR              GPIO_NUM_3   /* IR transmit LED (NEC), optional feature */
#define PIN_BLUE_LED        GPIO_NUM_4   /* Blue status LED, active-HIGH */
#define PIN_BUTTON          GPIO_NUM_9   /* BOOT/user button, active-LOW (external pull-up); hold at USB plug -> download */
#define PIN_RGB_POWER       GPIO_NUM_10  /* WS2812 load-switch enable — drive HIGH to power the pixel */
#define PIN_RGB_DATA        GPIO_NUM_11  /* WS2812 data (single RGB pixel) */
#define BOARD_HAS_WS2812    1
#define BOARD_HAS_BLUE_LED  1

/* ---- Moisture ADC: the Grove pin the *active* mode does NOT drive ---- */
#define MOISTURE_ADC_UNIT      ADC_UNIT_1
#define MOISTURE_ADC_CH_G1     ADC_CHANNEL_0   /* GPIO1 — used when in RELAY mode      */
#define MOISTURE_ADC_CH_G2     ADC_CHANNEL_1   /* GPIO2 — used when in TRANSISTOR mode */
#define MOISTURE_ADC_ATTEN     ADC_ATTEN_DB_12 /* ~0..3.1V full-scale for a 3V3 sensor */
#endif

/* ---- Actuator roles (common to both boards; the user's spec) ---- */
#define PUMP_TRANSISTOR_PIN PIN_G1       /* active-HIGH: HIGH = pump ON, LOW = OFF (safe) */
#define PUMP_RELAY_PIN      PIN_G2       /* active-LOW : LOW  = pump ON, HIGH = OFF (safe) */

/* Safe/inactive output levels (park levels used at boot and for the idle mode's pin) */
#define TRANSISTOR_OFF_LEVEL 0           /* FET gate LOW  -> pump off */
#define TRANSISTOR_ON_LEVEL  1
#define RELAY_OFF_LEVEL      1           /* relay IN HIGH -> de-energized -> pump off */
#define RELAY_ON_LEVEL       0
