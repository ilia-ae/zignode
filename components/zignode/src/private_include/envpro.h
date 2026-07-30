/*
 * envpro.h — readings from the M5Stack Unit ENV Pro (BME688) on the shared I2C bus.
 *
 * Fixed-point on purpose: the ESP32-C6 has no hardware FPU, and these units (temperature x100,
 * humidity x1000) are exactly what Zigbee's measurement clusters want, so nothing is converted
 * twice or rounded on the way.
 *
 * IAQ, eCO2 and VOC are absent from this struct on purpose: they are not sensor outputs. What the
 * BME688 measures is gas RESISTANCE — higher generally means cleaner air, but it is a raw figure,
 * not an index. The derived indices live behind iaq.h, computed from the gas_ohm below, and are
 * kept on the far side of that header so a caller reaching for a MEASUREMENT cannot pick up an
 * estimate by mistake. Anything displaying them must carry iaq.h's accuracy flag with them.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int16_t  temp_c100;    /* degrees Celsius x100                                    */
    uint32_t rh_m1000;     /* relative humidity % x1000                               */
    uint32_t press_pa;     /* pressure in pascals                                     */
    uint32_t gas_ohm;      /* gas sensor resistance in ohms (raw, not an IAQ index)   */
    bool     gas_valid;    /* the heater reached its setpoint; false = ignore gas_ohm */
    bool     valid;        /* a measurement has completed at least once               */
    uint16_t age_s;        /* seconds since that measurement                          */
} zn_env_t;

/* Is the sensor compiled in AND answering? */
bool zn_env_present(void);

/* Latest reading. Returns false when there is no sensor or nothing measured yet, in which case
 * `out` is untouched — callers must not display a zeroed struct as if it were 0 °C. */
bool zn_env_read(zn_env_t *out);
