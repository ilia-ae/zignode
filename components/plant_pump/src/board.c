/*
 * board.c — the built-in board descriptors, and the early bring-up that uses them.
 *
 * The numbers still come from board_pins.h, which stays the one file to read when you want to
 * know what is wired where. What changed is that the rest of the firmware no longer reads it:
 * every module asks pp_board() instead, so a new board is a new descriptor rather than a new
 * `#if` in six modules. See board.h.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "board.h"
#include "board_pins.h"
#include "pp_internal.h"

#include "esp_log.h"
#include "driver/gpio.h"

static const char *TAG = "board";

/* Fields a board does not have are GPIO_NUM_NC, so a consumer can ask "is there one?" instead
 * of asking "which board is this?" — the whole point of the descriptor. */
static const pp_board_t s_board = {
    .name             = BOARD_NAME,

    .pump_transistor  = PUMP_TRANSISTOR_PIN,
    .pump_relay       = PUMP_RELAY_PIN,
    .button           = PIN_BUTTON,

#if defined(BOARD_HAS_WS2812)
    .led_gpio         = PIN_RGB_DATA,
    .led_power        = PIN_RGB_POWER,
    .led_active_low   = false,
#else
    .led_gpio         = PIN_STATUS_LED,
    .led_power        = GPIO_NUM_NC,
    .led_active_low   = (STATUS_LED_ACTIVE_LOW != 0),
#endif
#if defined(BOARD_HAS_BLUE_LED)
    .led_secondary    = PIN_BLUE_LED,
#else
    .led_secondary    = GPIO_NUM_NC,
#endif

#if defined(PIN_IR)
    .ir               = PIN_IR,
#else
    .ir               = GPIO_NUM_NC,
#endif

#if defined(MOISTURE_ADC_UNIT)
    .adc_unit         = MOISTURE_ADC_UNIT,
    .adc_ch_transistor= MOISTURE_ADC_CH_G1,   /* G1 is the transistor pad on both boards */
    .adc_ch_relay     = MOISTURE_ADC_CH_G2,
    .adc_atten        = MOISTURE_ADC_ATTEN,
#else
    .adc_unit         = ADC_UNIT_1,
    .adc_ch_transistor= ADC_CHANNEL_0,
    .adc_ch_relay     = ADC_CHANNEL_1,
    .adc_atten        = ADC_ATTEN_DB_12,
#endif

#if defined(BOARD_HAS_RF_SWITCH)
    .rf_switch_pwr    = PIN_RF_SWITCH_PWR,
    .rf_ant_sel       = PIN_RF_ANT_SEL,
#else
    .rf_switch_pwr    = GPIO_NUM_NC,
    .rf_ant_sel       = GPIO_NUM_NC,
#endif
};

/* Weak on purpose — see board.h. */
__attribute__((weak)) const pp_board_t *pp_board(void)
{
    return &s_board;
}

esp_err_t pp_board_early_init(void)
{
    const pp_board_t *b = pp_board();

    if (b->rf_switch_pwr == GPIO_NUM_NC) {
        ESP_LOGI(TAG, "%s: no RF switch to configure", b->name);
        return ESP_OK;
    }

    /* XIAO ESP32-C6: the on-board FM8625H RF switch is UN-powered at reset. Pure ESP-IDF
     * (unlike the Arduino core) does not configure it, so we must: drive the switch pin LOW to
     * power it, and the select pin LOW for the ceramic antenna. Without this, 802.15.4 runs
     * ~30 dB down and joins are flaky or impossible — this is the bug that cost days. */
    uint64_t mask = 1ULL << b->rf_switch_pwr;
    if (b->rf_ant_sel != GPIO_NUM_NC) mask |= 1ULL << b->rf_ant_sel;

    gpio_config_t io = {
        .pin_bit_mask = mask,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RF-switch GPIO config failed: %s", esp_err_to_name(err));
        return err;
    }
    gpio_set_level(b->rf_switch_pwr, 0);                              /* power the switch ON */
    if (b->rf_ant_sel != GPIO_NUM_NC) gpio_set_level(b->rf_ant_sel, 0);  /* on-board ceramic */

    ESP_LOGI(TAG, "%s: RF switch ON (GPIO%d=0), antenna=ceramic (GPIO%d=0)",
             b->name, (int)b->rf_switch_pwr, (int)b->rf_ant_sel);
    return ESP_OK;
}
