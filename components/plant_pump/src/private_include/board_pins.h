/*
 * board_pins.h — per-board GPIO map, selected by CONFIG_PLANT_PUMP_BOARD_* (Kconfig), NOT by the
 * chip target: one chip can host more than one board (a bare XIAO C6 vs a XIAO C6 on the Seeed
 * Expansion Base). Boards:
 *   - M5NANOH2    -> M5Stack NanoH2 (ESP32-H2)  (SCH_M5NanoH2_v0.0.3_2025_08_20)
 *   - XIAO_C6     -> Seeed Studio XIAO ESP32-C6 (bare)
 *   - XIAO_C6_EXP -> the same C6 on the Expansion Base (OLED / PCF8563 RTC / buzzer / microSD)
 *   - CUSTOM      -> the app supplies board_pins_custom.h (on the include path) + a weak pp_board()
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include "driver/gpio.h"
#include "hal/adc_types.h"

#if defined(CONFIG_PLANT_PUMP_BOARD_XIAO_C6) || defined(CONFIG_PLANT_PUMP_BOARD_XIAO_C6_EXP)
/* ======================= Seeed Studio XIAO ESP32-C6 (base) =======================
 * Shared by the bare board and the Expansion Base. Pad->GPIO from the Seeed wiki. Pump on D9/D10
 * (plain GPIO, NON-strapping -> safe to drive from boot). One monochrome user LED. The 2.4 GHz RF
 * switch MUST be initialised in firmware (board.c; GPIO3 is internal to the module, not a pad) or
 * Zigbee is crippled. */
#define PIN_G1              GPIO_NUM_20  /* D9  — transistor gate (active-HIGH) */
#define PIN_G2              GPIO_NUM_18  /* D10 — relay IN (active-LOW)         */
#define PIN_STATUS_LED      GPIO_NUM_15  /* on-board user LED, ACTIVE-LOW (write 0 = ON) */
#define STATUS_LED_ACTIVE_LOW 1
#define BOARD_STATUS_LED_SIMPLE 1        /* single GPIO LED, not a WS2812 */
#define BOARD_HAS_RF_SWITCH 1
#define PIN_RF_SWITCH_PWR   GPIO_NUM_3   /* LOW = FM8625H RF switch powered ON  */
#define PIN_RF_ANT_SEL      GPIO_NUM_14  /* LOW = on-board ceramic, HIGH = u.FL */

#if defined(CONFIG_PLANT_PUMP_BOARD_XIAO_C6_EXP)
/* ---- + Seeed Expansion Base peripherals. Pins are the XIAO logical pads the Expansion routes
 * each peripheral to (Seeed wiki): OLED+RTC on I2C (SDA=D4, SCL=D5); buzzer on D3; microSD SPI on
 * D8/D9/D10 with CS=D2; the Expansion's own user button on D1. NOTE: the SD MISO/MOSI pads (D9/D10)
 * OVERLAP the pump pads — SD is OFF by default and enabling it needs the pump-pin overrides (see
 * Kconfig + docs/BOARDS.md). VERIFY every GPIO below against the XIAO-C6 pad map + the Expansion
 * schematic before wiring hardware. ---- */
#define BOARD_NAME          "XIAO-C6+Exp"
#define PIN_BUTTON          GPIO_NUM_1   /* D1 — Expansion user button (XIAO's own GPIO9 is covered when mounted) */
#define BOARD_HAS_I2C       1
#define PIN_I2C_SDA         GPIO_NUM_22  /* D4 */
#define PIN_I2C_SCL         GPIO_NUM_23  /* D5 */
#define BOARD_HAS_OLED      1
#define OLED_I2C_ADDR       0x3C         /* SSD1306 128x64 */
#define BOARD_HAS_RTC       1
#define RTC_I2C_ADDR        0x51         /* PCF8563 */
#define BOARD_HAS_BUZZER    1
#define PIN_BUZZER          GPIO_NUM_21  /* D3 (passive buzzer) */
#define BOARD_HAS_SD        1
#define PIN_SD_SCK          GPIO_NUM_19  /* D8  */
#define PIN_SD_MISO         GPIO_NUM_20  /* D9  — OVERLAPS PIN_G1 (transistor) */
#define PIN_SD_MOSI         GPIO_NUM_18  /* D10 — OVERLAPS PIN_G2 (relay)      */
#define PIN_SD_CS           GPIO_NUM_2   /* D2  */
#else
/* ---- bare XIAO C6 ---- */
#define BOARD_NAME          "XIAO-ESP32C6"
#define PIN_BUTTON          GPIO_NUM_9   /* BOOT/user button, active-LOW (strapping; hold at reset -> download) */
#endif

#elif defined(CONFIG_PLANT_PUMP_BOARD_M5NANOH2)
/* ======================= M5Stack NanoH2 (ESP32-H2) ======================= */
#define BOARD_NAME          "M5NanoH2"

/* ---- Grove port (HY2.0-4P): the two user signal pins ---- */
#define PIN_G1              GPIO_NUM_1   /* Grove white  — transistor gate (active-HIGH), ADC1_CH0 */
#define PIN_G2              GPIO_NUM_2   /* Grove yellow — relay IN (active-LOW),         ADC1_CH1 */

/* ---- On-board peripherals ---- */
#define PIN_IR              GPIO_NUM_3   /* IR transmit LED (NEC), optional feature */
#define BOARD_HAS_IR        1
#define PIN_BLUE_LED        GPIO_NUM_4   /* Blue status LED, active-HIGH */
#define PIN_BUTTON          GPIO_NUM_9   /* BOOT/user button, active-LOW (external pull-up); hold at USB plug -> download */
#define PIN_RGB_POWER       GPIO_NUM_10  /* WS2812 load-switch enable — drive HIGH to power the pixel */
#define PIN_RGB_DATA        GPIO_NUM_11  /* WS2812 data (single RGB pixel) */
#define BOARD_HAS_WS2812    1
#define BOARD_HAS_BLUE_LED  1

/* ---- Moisture ADC: the Grove pin the *active* mode does NOT drive ---- */
#define MOISTURE_ADC_UNIT      ADC_UNIT_1
#define BOARD_HAS_MOISTURE_ADC 1
#define MOISTURE_ADC_CH_G1     ADC_CHANNEL_0   /* GPIO1 — used when in RELAY mode      */
#define MOISTURE_ADC_CH_G2     ADC_CHANNEL_1   /* GPIO2 — used when in TRANSISTOR mode */
#define MOISTURE_ADC_ATTEN     ADC_ATTEN_DB_12 /* ~0..3.1V full-scale for a 3V3 sensor */

#elif defined(CONFIG_PLANT_PUMP_BOARD_CUSTOM)
/* The application supplies the pin map on the include path and (usually) a weak pp_board(). */
#include "board_pins_custom.h"

#else
#error "plant_pump: no board selected — set CONFIG_PLANT_PUMP_BOARD_* (menuconfig). See board_pins.h."
#endif

/* ---- Actuator roles (common to both boards; the user's spec) ---- */
#define PUMP_TRANSISTOR_PIN PIN_G1       /* active-HIGH: HIGH = pump ON, LOW = OFF (safe) */
#define PUMP_RELAY_PIN      PIN_G2       /* active-LOW : LOW  = pump ON, HIGH = OFF (safe) */

/* Actuator polarity now lives in board.h, next to the pin roles it describes. */
