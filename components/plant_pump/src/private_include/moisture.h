/*
 * moisture.h — soil-moisture ADC on the Grove pin the active pump mode does NOT drive.
 *   relay mode      -> read G1 (ADC1_CH0)
 *   transistor mode -> read G2 (ADC1_CH1)
 * A capacitive sensor reads HIGH raw when dry, LOW raw when wet (mapping is inverted).
 * See docs/DESIGN.md §1 (the 2-pin constraint) and §3 (EP13 humidity reporting).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "pump_control.h"

/* Initialize ADC oneshot + calibration on the pin complementary to the current mode. */
esp_err_t pp_moisture_init(void);

/* Re-point the ADC channel after a mode change. If the required moisture pin equals
 * the active pump pin (both actuators wired), moisture is disabled and a warning logged. */
void pp_moisture_on_mode_change(pump_mode_t new_mode);

/* Master enable (sensor not installed / no free pin). Persisted by caller. */
void pp_moisture_set_enabled(bool en);
bool pp_moisture_is_enabled(void);

/* Two-point field calibration: raw ADC in air (dry ~0%) and in water (saturated ~100%). */
void pp_moisture_set_calibration(uint16_t raw_air, uint16_t raw_water);

/* Latest soil moisture 0..100 %, or -1 when disabled/faulted. Averages MOISTURE_SAMPLES. */
int pp_moisture_read_percent(void);

/* true if the most recent read was valid (present + in range). */
bool pp_moisture_ok(void);

/* Latest raw ADC value (for calibration UX / diagnostics). */
uint16_t pp_moisture_last_raw(void);
