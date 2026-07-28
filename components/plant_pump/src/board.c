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
#include "nvs.h"

static const char *TAG = "board";

/* Fields a board does not have are GPIO_NUM_NC, so a consumer can ask "is there one?" instead
 * of asking "which board is this?" — the whole point of the descriptor. */
static const pp_board_t s_board = {
    .name             = BOARD_NAME,

    /* Pump pins normally come from the board map; the two Kconfig overrides (default -1) relocate
     * them, e.g. to free D9/D10 for the SD card on the Expansion Base. See docs/BOARDS.md. */
    .pump_transistor  = (CONFIG_PLANT_PUMP_PIN_TRANSISTOR_GPIO >= 0)
                            ? (gpio_num_t)CONFIG_PLANT_PUMP_PIN_TRANSISTOR_GPIO : PUMP_TRANSISTOR_PIN,
    .pump_relay       = (CONFIG_PLANT_PUMP_PIN_RELAY_GPIO >= 0)
                            ? (gpio_num_t)CONFIG_PLANT_PUMP_PIN_RELAY_GPIO : PUMP_RELAY_PIN,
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

#if defined(BOARD_HAS_I2C)
    .i2c_sda          = PIN_I2C_SDA,
    .i2c_scl          = PIN_I2C_SCL,
#else
    .i2c_sda          = GPIO_NUM_NC,
    .i2c_scl          = GPIO_NUM_NC,
#endif
#if defined(BOARD_HAS_BUZZER)
    .buzzer           = PIN_BUZZER,
#else
    .buzzer           = GPIO_NUM_NC,
#endif
#if defined(BOARD_HAS_SD)
    .sd_sck           = PIN_SD_SCK,
    .sd_miso          = PIN_SD_MISO,
    .sd_mosi          = PIN_SD_MOSI,
    .sd_cs            = PIN_SD_CS,
#else
    .sd_sck           = GPIO_NUM_NC,
    .sd_miso          = GPIO_NUM_NC,
    .sd_mosi          = GPIO_NUM_NC,
    .sd_cs            = GPIO_NUM_NC,
#endif
};

/* Weak on purpose — see board.h. */
__attribute__((weak)) const pp_board_t *pp_board(void)
{
    return &s_board;
}

#define NVS_NS       "plantpump"
#define NVS_KEY_ANT  "ant_ext"

bool pp_board_antenna_external(void)
{
    nvs_handle_t h;
    uint8_t v = 0;                       /* on-board ceramic by default */
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, NVS_KEY_ANT, &v) != ESP_OK) v = 0;
        nvs_close(h);
    }
    return v != 0;
}

esp_err_t pp_board_set_antenna(bool external)
{
    const pp_board_t *b = pp_board();
    if (b->rf_ant_sel == GPIO_NUM_NC) return ESP_ERR_NOT_SUPPORTED;

    /* HIGH selects the u.FL connector on the XIAO C6, LOW the on-board ceramic. */
    gpio_set_level(b->rf_ant_sel, external ? 1 : 0);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_u8(h, NVS_KEY_ANT, external ? 1 : 0);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGW(TAG, "antenna -> %s", external ? "external (u.FL)" : "on-board ceramic");
    return err;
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

    /* Restore the stored choice rather than forcing ceramic: a device deployed behind a wall
     * on an external whip must come back on that whip after a power cut, not lose the network
     * until someone reconfigures it. */
    const bool ext = pp_board_antenna_external();
    if (b->rf_ant_sel != GPIO_NUM_NC) gpio_set_level(b->rf_ant_sel, ext ? 1 : 0);

    ESP_LOGI(TAG, "%s: RF switch ON (GPIO%d=0), antenna=%s (GPIO%d=%d)",
             b->name, (int)b->rf_switch_pwr, ext ? "external u.FL" : "on-board ceramic",
             (int)b->rf_ant_sel, ext ? 1 : 0);
    return ESP_OK;
}
