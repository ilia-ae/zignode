/*
 * i2c_bus.c — see i2c_bus.h. Lazily creates one shared I2C master bus from the board descriptor.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "i2c_bus.h"
#include "board.h"
#include "zn_internal.h"
#include "esp_log.h"

#if defined(BOARD_HAS_I2C)

static const char *TAG = "i2c";

static i2c_master_bus_handle_t s_bus;

i2c_master_bus_handle_t zn_i2c_bus(void)
{
    if (s_bus) return s_bus;

    const zn_board_t *b = zn_board();
    i2c_master_bus_config_t cfg = {
        .i2c_port                     = -1,                    /* let the driver pick a free port */
        .sda_io_num                   = b->i2c_sda,
        .scl_io_num                   = b->i2c_scl,
        .clk_source                   = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt            = 7,
        .flags.enable_internal_pullup = true,                  /* the Expansion Base has its own,
                                                                * but a bare board with a Grove
                                                                * OLED may not — harmless either way */
    };
    esp_err_t e = i2c_new_master_bus(&cfg, &s_bus);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "bus init failed (SDA%d/SCL%d): %s",
                 (int)b->i2c_sda, (int)b->i2c_scl, esp_err_to_name(e));
        s_bus = NULL;
        return NULL;
    }
    ESP_LOGI(TAG, "shared I2C bus up (SDA%d/SCL%d)", (int)b->i2c_sda, (int)b->i2c_scl);
    return s_bus;
}

#else  /* no I2C on this board */

i2c_master_bus_handle_t zn_i2c_bus(void) { return NULL; }

#endif
