/*
 * i2c_bus.h — the one shared I2C master bus (component-private).
 *
 * The OLED and the PCF8563 RTC sit on the same two pins (board descriptor i2c_sda/i2c_scl), so
 * they share one bus created lazily on first use. Either module calls zn_i2c_bus() from its
 * init; whoever gets there first creates it. Returns NULL on a board without I2C (BOARD_HAS_I2C
 * undefined) or if creation failed — callers must null-check and degrade.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include "driver/i2c_master.h"

i2c_master_bus_handle_t zn_i2c_bus(void);

/* The SECOND port (D6/D7 on a XIAO) when it is configured as I2C — see ZIGNODE_PORT2_MODE.
 * Returns NULL when the port is unused or set to UART, so callers need no conditional
 * compilation of their own. */
i2c_master_bus_handle_t zn_i2c_bus2(void);
