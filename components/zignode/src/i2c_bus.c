/*
 * i2c_bus.c — see i2c_bus.h. Lazily creates the shared I2C master bus from the board descriptor,
 * plus the optional SECOND PORT (D6/D7 on a XIAO) when it is configured as I2C.
 *
 * That port's role is a config choice rather than a fixed function, because the pins are wired to
 * a header and what gets plugged in is a deployment decision: I2C for another sensor unit, UART
 * for a serial peripheral, or nothing at all. See ZIGNODE_PORT2_MODE.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "i2c_bus.h"
#include "board.h"
#include "zn_internal.h"
#include "esp_log.h"
#include "soc/soc_caps.h"

#if defined(BOARD_HAS_I2C)

static const char *TAG = "i2c";

static i2c_master_bus_handle_t s_bus;
#if CONFIG_ZIGNODE_PORT2_I2C
static i2c_master_bus_handle_t s_bus2;
#endif

/* Probe every 7-bit address once and log what answered. Worth the ~100 ms at boot: a unit wired to
 * the wrong pins, strapped to the wrong address, or simply unpowered looks exactly like one whose
 * driver is broken — and telling those apart otherwise costs a debugging session. */
static void scan(i2c_master_bus_handle_t bus, const char *what)
{
    char found[112];
    int n = 0, len = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
        if (i2c_master_probe(bus, a, 20) != ESP_OK) continue;
        n++;
        if (len < (int)sizeof(found) - 8) {
            len += snprintf(found + len, sizeof(found) - (size_t)len, " 0x%02x", a);
        }
    }
    if (n) ESP_LOGI(TAG, "%s: %d device(s):%s", what, n, found);
    else   ESP_LOGW(TAG, "%s: nothing answered — check wiring, power and address straps", what);
}

static i2c_master_bus_handle_t make(int sda, int scl, const char *what,
                                    i2c_master_bus_handle_t *slot)
{
    if (*slot) return *slot;

    i2c_master_bus_config_t cfg = {
        .i2c_port                     = -1,                    /* let the driver pick a free port */
        .sda_io_num                   = sda,
        .scl_io_num                   = scl,
        .clk_source                   = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt            = 7,
        .flags.enable_internal_pullup = true,                  /* the Expansion Base has its own,
                                                                * but a bare board with a Grove
                                                                * OLED may not — harmless either way */
    };
    esp_err_t e = i2c_new_master_bus(&cfg, slot);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s init failed (SDA%d/SCL%d): %s", what, sda, scl, esp_err_to_name(e));
        /* ESP_ERR_NOT_FOUND here means "no free I2C controller", which on this family is a
         * HARDWARE limit, not a misconfiguration — and the bare error code sends people hunting
         * through their wiring instead. The ESP32-C6 has exactly one HP I2C peripheral
         * (SOC_HP_I2C_NUM == 1); the second in SOC_I2C_NUM is the LP controller, which is wired
         * only to the LP pads (GPIO0-7) and cannot reach D6/D7. */
        if (e == ESP_ERR_NOT_FOUND) {
            ESP_LOGE(TAG, "  this chip has %d HP I2C controller(s) and it is already in use — "
                          "put the unit on the shared bus (I2C is multi-drop; addresses differ) "
                          "or use the port as UART instead", SOC_HP_I2C_NUM);
        }
        *slot = NULL;
        return NULL;
    }
    ESP_LOGI(TAG, "%s up (SDA%d/SCL%d)", what, sda, scl);
    scan(*slot, what);
    return *slot;
}

i2c_master_bus_handle_t zn_i2c_bus(void)
{
    const zn_board_t *b = zn_board();
    return make(b->i2c_sda, b->i2c_scl, "shared I2C bus", &s_bus);
}

#if CONFIG_ZIGNODE_PORT2_I2C
i2c_master_bus_handle_t zn_i2c_bus2(void)
{
    return make(CONFIG_ZIGNODE_PORT2_SDA_GPIO, CONFIG_ZIGNODE_PORT2_SCL_GPIO,
                "port2 I2C bus", &s_bus2);
}
#else
i2c_master_bus_handle_t zn_i2c_bus2(void) { return NULL; }
#endif

#else  /* no I2C on this board */

i2c_master_bus_handle_t zn_i2c_bus(void)  { return NULL; }
i2c_master_bus_handle_t zn_i2c_bus2(void) { return NULL; }

#endif
