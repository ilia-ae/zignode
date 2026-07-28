/*
 * board.h — the board as DATA, plus the early bring-up that must run before the radio.
 *
 * Every pin, ADC channel and polarity the firmware touches lives in one descriptor instead of
 * being scattered through `#if CONFIG_IDF_TARGET_*` blocks in six different modules. Two
 * reasons, both learned here:
 *
 *   - Adding the XIAO C6 meant editing pump_control.c, moisture.c, status_led.c, button.c,
 *     ir_blaster.c and board.c. A third board should mean writing a descriptor, nothing else.
 *   - pp_board() is deliberately WEAK. An application can define its own and support a board
 *     this component has never heard of without patching the component at all — which is the
 *     difference between a reusable component and our firmware with a config file.
 *
 * What stays compile-time: which *variant* of a feature is built (a WS2812 pulls in led_strip,
 * a plain LED does not). A descriptor cannot un-link a driver, so capability selection remains
 * board-capability macros; only the numbers moved.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "driver/gpio.h"
#include "hal/adc_types.h"

/* Pulled in for the board CAPABILITY macros only (BOARD_HAS_WS2812, BOARD_STATUS_LED_SIMPLE,
 * ...). Those decide which variant of a feature is COMPILED, which a runtime descriptor
 * cannot do — a struct field cannot un-link the WS2812 driver. Consumers include board.h and
 * nothing else; board_pins.h stays the one place the raw numbers are written down. */
#include "board_pins.h"

/* Actuator polarity. Constants rather than descriptor fields because they are a wiring
 * contract the whole firmware depends on — pump_control.c parks BOTH pins at their off level
 * at boot, before it knows anything else — and a board that inverted one would be a different
 * safety story, not a different number. */
#define TRANSISTOR_OFF_LEVEL 0           /* FET gate LOW  -> pump off                 */
#define TRANSISTOR_ON_LEVEL  1
#define RELAY_OFF_LEVEL      1           /* relay IN HIGH -> de-energized -> pump off */
#define RELAY_ON_LEVEL       0

typedef struct {
    const char   *name;

    /* ---- actuators. Roles, not pin names: the transistor path is active-HIGH and the relay
     * path active-LOW, and pump_control.c is the only code allowed to drive either. ---- */
    gpio_num_t    pump_transistor;
    gpio_num_t    pump_relay;

    gpio_num_t    button;              /* active-LOW                                        */

    /* ---- status LED ---- */
    gpio_num_t    led_gpio;            /* the LED itself, or WS2812 data                    */
    gpio_num_t    led_power;           /* WS2812 load switch, else GPIO_NUM_NC              */
    gpio_num_t    led_secondary;       /* separate activity LED, else GPIO_NUM_NC           */
    bool          led_active_low;

    gpio_num_t    ir;                  /* IR transmit LED, else GPIO_NUM_NC                 */

    /* ---- soil-moisture ADC. Read on whichever pump pin the active mode does NOT drive, so
     * both channels are described and moisture.c picks by mode. ---- */
    adc_unit_t    adc_unit;
    adc_channel_t adc_ch_transistor;   /* channel sitting on pump_transistor                */
    adc_channel_t adc_ch_relay;        /* channel sitting on pump_relay                     */
    adc_atten_t   adc_atten;

    /* ---- 2.4 GHz front end. Not decoration: leaving the XIAO C6's switch un-driven costs
     * ~30 dB and makes Zigbee unjoinable. GPIO_NUM_NC on boards without one. ---- */
    gpio_num_t    rf_switch_pwr;       /* drive LOW to power the switch                     */
    gpio_num_t    rf_ant_sel;          /* LOW = on-board ceramic, HIGH = u.FL               */

    /* ---- Expansion-Base peripherals (Seeed XIAO Expansion Base). GPIO_NUM_NC when absent; a
     * module checks BOARD_HAS_* (or the field) before touching hardware. I2C is shared by the
     * OLED and the RTC. SD MISO/MOSI may overlap the pump pins — see board_pins.h. ---- */
    gpio_num_t    i2c_sda;             /* shared I2C bus, else NC                            */
    gpio_num_t    i2c_scl;
    gpio_num_t    buzzer;              /* passive buzzer (LEDC), else NC                    */
    gpio_num_t    sd_sck;              /* microSD over SPI, else NC                          */
    gpio_num_t    sd_miso;
    gpio_num_t    sd_mosi;
    gpio_num_t    sd_cs;
} pp_board_t;

/* The active board. WEAK — define your own to add a board without touching this component. */
const pp_board_t *pp_board(void);

/* Call FIRST, before the Zigbee stack starts: drives the RF front end on boards that have one
 * and is a no-op on boards that do not. */
esp_err_t pp_board_early_init(void);

/* Antenna select, on boards that have one (rf_ant_sel != GPIO_NUM_NC).
 *
 * The XIAO C6 carries a ceramic chip antenna and a u.FL connector, switched by a GPIO. The
 * on-board one is the sane default — it needs no parts and measures fine — but a pump inside a
 * metal enclosure or behind a wall is exactly the case where an external whip earns its keep,
 * and re-flashing to find out is a poor way to experiment. Persisted in NVS.
 *
 * Both radios share this switch: changing it moves Wi-Fi and Zigbee together. */
bool      pp_board_antenna_external(void);
esp_err_t pp_board_set_antenna(bool external);
