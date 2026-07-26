/*
 * app_main.c — application entry point.
 *
 * All firmware logic lives in the reusable `plant_pump` component
 * (components/plant_pump). This file only chooses the configuration and starts it.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "esp_err.h"
#include "plant_pump.h"

void app_main(void)
{
    plant_pump_config_t cfg = PLANT_PUMP_CONFIG_DEFAULT();

    /* Fatal only if the pump safety core fails to park the actuators — in that case
     * aborting (and rebooting) is the correct behaviour. */
    ESP_ERROR_CHECK(plant_pump_run(&cfg));
}
