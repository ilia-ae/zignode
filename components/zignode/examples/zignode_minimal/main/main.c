/*
 * Minimal zignode application: start the firmware with default settings.
 *
 * Everything (pump safety, moisture, auto-watering, LED, button, event log, Zigbee
 * Router endpoints + OTA) lives in the component. See its README for the required
 * partition table and sdkconfig lines.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "esp_err.h"
#include "zignode.h"

void app_main(void)
{
    zignode_config_t cfg = ZIGNODE_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(zignode_run(&cfg));
}
