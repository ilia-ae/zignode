/*
 * i2c_bus.h — the one shared I2C master bus (component-private).
 *
 * The OLED and the PCF8563 RTC sit on the same two pins (board descriptor i2c_sda/i2c_scl), so
 * they share one bus created lazily on first use. Either module calls pp_i2c_bus() from its
 * init; whoever gets there first creates it. Returns NULL on a board without I2C (BOARD_HAS_I2C
 * undefined) or if creation failed — callers must null-check and degrade.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include "driver/i2c_master.h"

i2c_master_bus_handle_t pp_i2c_bus(void);
