/*
 * ir_blaster.h — NEC infrared transmitter on the M5NanoH2's on-board IR LED (GPIO3).
 *
 * Optional feature, gated by CONFIG_PLANT_PUMP_ENABLE_IR (Kconfig). When the feature is
 * disabled the implementation collapses to no-op stubs so the project still links.
 *
 * Driven from Zigbee: writing custom cluster 0xFC00 attribute 0x000A (ir_nec, u32)
 * with (address << 16) | command emits one NEC frame via pp_ir_send_nec().
 *
 * Uses the RMT peripheral (1 MHz resolution) with a 38 kHz / 33 % carrier.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the RMT TX channel, 38 kHz carrier and NEC encoder on PIN_IR (GPIO3).
 * Idempotent; safe to call once from app_main before the Zigbee task starts.
 * Returns ESP_OK on success (also ESP_OK as a no-op when IR is disabled). */
esp_err_t pp_ir_blaster_init(void);

/* Transmit a single NEC frame (blocking until the frame has been sent on the wire).
 * `address` and `command` are the raw 16-bit NEC fields (the encoder emits each byte
 * and its logical inverse per the NEC protocol). Thread-safe. */
esp_err_t pp_ir_send_nec(uint16_t address, uint16_t command);

/* Transmit an arbitrary carrier-modulated mark/space sequence. `durations` is an
 * alternating list of ON (mark) / OFF (space) times in microseconds, starting with a
 * mark; `count` is the number of entries. Useful for non-NEC remotes. Thread-safe. */
esp_err_t pp_ir_send_raw(const uint16_t *durations, size_t count);

#ifdef __cplusplus
}
#endif
