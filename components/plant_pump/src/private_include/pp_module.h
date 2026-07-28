/*
 * pp_module.h — the uniform peripheral-module interface + the registry driver.
 *
 * A module is a self-contained unit (status LED, IR, Wi-Fi, and the new OLED / beeper / RTC / SD)
 * described by ONE pp_module_t it exports. The registry is an explicit, ordered array of these in
 * pp_registry.c; the core iterates it instead of naming each module by hand. Order in that array
 * is load-bearing (docs/DESIGN.md §2): the pump is parked OFF before the array runs, and the
 * radio band stays last. Adding a peripheral = new file + descriptor + one #if-guarded line in
 * the array + a Kconfig gate — never an edit to plant_pump.c's wiring. See docs/MODULES.md.
 *
 * There is intentionally NO fatal flag: the one fatal init (pp_pump_control_init) stays an
 * explicit prologue in plant_pump.c, so the registry loop is uniformly log-and-continue.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include "esp_err.h"
#include "pp_event.h"

typedef struct pp_module {
    const char *name;
    esp_err_t (*init)(void);                     /* plant_pump_init() phase; NULL = none */
    esp_err_t (*start)(void);                    /* plant_pump_start() radio phase; NULL = none */
    void      (*on_event)(const pp_event_t *ev); /* broadcast subscriber; NULL = none */
} pp_module_t;

/* Registry driver (pp_registry.c). Each iterates the array in order, logging and continuing on a
 * module's failure (the pump core is the only hard requirement and is initialised before these). */
void      pp_registry_init_all(void);
esp_err_t pp_registry_start_all(void);

/* Bridges: the pump/engine single-slot callbacks are pointed at these, which turn a state change
 * into a pp_broadcast(). Registered by plant_pump.c AFTER every core module has initialised. */
void pp_pump_bridge(bool on, uint8_t flags);
void pp_sched_bridge(bool watering);
