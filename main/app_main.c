/*
 * app_main.c — application entry point.
 *
 * All firmware logic lives in the reusable `zignode` component
 * (components/zignode). This file only chooses the configuration and starts it.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "esp_err.h"
#include "zignode.h"

void app_main(void)
{
    zignode_config_t cfg = ZIGNODE_CONFIG_DEFAULT();

    /* Fatal only if the pump safety core fails to park the actuators — in that case
     * aborting (and rebooting) is the correct behaviour. */
    ESP_ERROR_CHECK(zignode_run(&cfg));
}
