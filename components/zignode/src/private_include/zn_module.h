/*
 * zn_module.h — the uniform peripheral-module interface + the registry driver.
 *
 * A module is a self-contained unit (status LED, IR, Wi-Fi, and the new OLED / beeper / RTC / SD)
 * described by ONE zn_module_t it exports. The registry is an explicit, ordered array of these in
 * zn_registry.c; the core iterates it instead of naming each module by hand. Order in that array
 * is load-bearing (docs/DESIGN.md §2): the pump is parked OFF before the array runs, and the
 * radio band stays last. Adding a peripheral = new file + descriptor + one #if-guarded line in
 * the array + a Kconfig gate — never an edit to zignode.c's wiring. See docs/MODULES.md.
 *
 * There is intentionally NO fatal flag: the one fatal init (zn_pump_control_init) stays an
 * explicit prologue in zignode.c, so the registry loop is uniformly log-and-continue.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include "esp_err.h"
#include "zn_event.h"

typedef struct zn_module {
    const char *name;
    esp_err_t (*init)(void);                     /* zignode_init() phase; NULL = none */
    esp_err_t (*start)(void);                    /* zignode_start() radio phase; NULL = none */
    void      (*on_event)(const zn_event_t *ev); /* broadcast subscriber; NULL = none */
} zn_module_t;

/* Registry driver (zn_registry.c). Each iterates the array in order, logging and continuing on a
 * module's failure (the pump core is the only hard requirement and is initialised before these). */
void      zn_registry_init_all(void);
esp_err_t zn_registry_start_all(void);

/* Bridges: the pump/engine single-slot callbacks are pointed at these, which turn a state change
 * into a zn_broadcast(). Registered by zignode.c AFTER every core module has initialised. */
void zn_pump_bridge(bool on, uint8_t flags);
void zn_sched_bridge(bool watering);
