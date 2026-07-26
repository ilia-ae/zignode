/*
 * Minimal plant_pump application: start the firmware with default settings.
 *
 * Everything (pump safety, moisture, auto-watering, LED, button, event log, Zigbee
 * Router endpoints + OTA) lives in the component. See its README for the required
 * partition table and sdkconfig lines.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "esp_err.h"
#include "plant_pump.h"

void app_main(void)
{
    plant_pump_config_t cfg = PLANT_PUMP_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(plant_pump_run(&cfg));
}
