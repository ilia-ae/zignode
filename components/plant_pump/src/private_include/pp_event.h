/*
 * pp_event.h — the in-process event a module can react to (component-private).
 *
 * Replaces the hard-coded fan-out that used to live in plant_pump.c (on_pump_state /
 * on_sched_state / pp_notify_*). A producer emits one pp_event_t; pp_broadcast() delivers it to
 * EVERY registered module's on_event in registry order, so "pump turned on" reaches the status
 * LED, the event log, the Zigbee reporter — and now the OLED and the beeper — without any of them
 * being wired in by hand. The single-slot pp_pump/we callbacks still exist; they feed a bridge
 * that calls pp_broadcast() (see pp_registry.c).
 *
 * Contract for on_event handlers: they run in the pump-callback, esp_timer (max-runtime), engine
 * and button contexts — same as the old single fan-out — but now several run per event, so each
 * MUST be O(1) and non-blocking (latch a value, enqueue, debounced write). And because a
 * broadcast can fire before plant_pump_start() brings the radio up, any radio-touching handler
 * (pp_zigbee_report_*) must be a no-op until the stack is up.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    PP_EV_PUMP,            /* pump ON/OFF transition            */
    PP_EV_SCHED,           /* engine entered/left a watering cycle */
    PP_EV_MOISTURE,        /* new soil reading (percent, < 0 = none) */
    PP_EV_AUTO,            /* automation master switch toggled  */
    PP_EV_FACTORY_RESET,   /* a local actor asked for a reset   */
} pp_event_type_t;

typedef struct {
    pp_event_type_t type;
    union {
        struct { bool on; uint8_t flags; } pump;        /* flags = PUMP_FLAG_* (pump_control.h) */
        struct { bool watering; }          sched;
        struct { int  percent; }           moisture;
        struct { bool enabled; }           automation;
    };
} pp_event_t;

/* Fan an event out to every registered module's on_event, in registry order. Cheap to call from
 * any of the producer contexts above; does nothing for modules without an on_event hook. */
void pp_broadcast(const pp_event_t *ev);
