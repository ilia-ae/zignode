/*
 * board.c — early board-specific hardware bring-up (RF switch / antenna).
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

esp_err_t pp_board_early_init(void)
{
#if defined(BOARD_HAS_RF_SWITCH)
    /* XIAO ESP32-C6: the on-board FM8625H RF switch is UN-powered at reset. Pure
     * ESP-IDF (unlike the Arduino core) does not configure it, so we must: drive
     * GPIO3 LOW to power the switch, and GPIO14 LOW to select the ceramic antenna.
     * Without this, 802.15.4/Zigbee runs ~30 dB down and joins are flaky/impossible. */
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << PIN_RF_SWITCH_PWR) | (1ULL << PIN_RF_ANT_SEL),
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
    gpio_set_level(PIN_RF_SWITCH_PWR, 0);   /* power the RF switch ON */
    gpio_set_level(PIN_RF_ANT_SEL, 0);      /* 0 = on-board ceramic antenna */
    ESP_LOGI(TAG, "%s: RF switch ON (GPIO%d=0), antenna=ceramic (GPIO%d=0)",
             BOARD_NAME, PIN_RF_SWITCH_PWR, PIN_RF_ANT_SEL);
#else
    ESP_LOGI(TAG, "%s: no RF switch to configure", BOARD_NAME);
#endif
    return ESP_OK;
}
