/*
 * pp_notify.h — internal notification seam (component-private).
 *
 * Modules that are not transport-aware (scheduler, button, …) must NOT call zigbee_*
 * directly: it makes every one of them depend on the radio and blocks adding a second
 * transport (e.g. the web UI on the ESP32-C6). They call these wrappers instead, and
 * plant_pump.c — the one place that already owns the wiring — fans the notification out.
 *
 * These are thin by design: today each one just forwards to the Zigbee reporter, so the
 * behaviour is identical to the direct call it replaced.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>

/* Soil-moisture reading produced by the scheduler tick (percent, or < 0 = no reading). */
void pp_notify_moisture(int percent);

/* Auto-watering enable state changed locally (e.g. by a button double-press). */
void pp_notify_auto(bool enabled);

/* A local actor (long button press) asked for a factory reset. */
void pp_request_factory_reset(void);
