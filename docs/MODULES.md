<!-- SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae> -->
# Modules

The firmware is a fixed **core** plus **modules** that are compiled in per-board and per-need. The
core (pump safety, watering engine, Zigbee, settings, event log, time) never changes when you add a
peripheral; a module plugs in as data.

## The contract (`pp_module.h`)

Each module exports one descriptor:

```c
typedef struct pp_module {
    const char *name;
    esp_err_t (*init)(void);                     // plant_pump_init() phase (pre-radio); NULL = none
    esp_err_t (*start)(void);                    // plant_pump_start() radio phase; NULL = none
    void      (*on_event)(const pp_event_t *ev); // broadcast subscriber; NULL = none
} pp_module_t;
```

* **`init`** runs in `plant_pump_init()`, after the pump is parked OFF (the CORE band).
* **`start`** runs in `plant_pump_start()`, when the radio comes up (the RADIO band — keep it late).
* **`on_event`** is called by `pp_broadcast()` for every event, in registry order. It runs in the
  pump-callback / esp_timer / engine / button contexts, so it **must be O(1) and non-blocking**
  (latch a value, enqueue, arm a one-shot). Anything touching the radio must be a no-op before the
  stack is up.

Events (`pp_event.h`): `PP_EV_PUMP` (on/off + flags), `PP_EV_SCHED`, `PP_EV_MOISTURE`, `PP_EV_AUTO`,
`PP_EV_FACTORY_RESET`. Producers emit them via the pump/engine bridges and the `pp_notify_*` seam;
`web_ui` stays pull-based (it reads getters).

## The registry (`pp_registry.c`)

One explicit, ordered array of `const pp_module_t*`, each entry `#if`-guarded. Order is
**load-bearing**: the CORE band runs after the pump is safe, the RADIO band stays last. It is an
explicit array (not linker-section auto-collection) precisely so that ordering is a reviewable
decision and a disabled module can't be silently dropped by `--gc-sections`.

## Adding a module (e.g. a new sensor)

1. Write `src/foo.c` following the existing shape (see `beeper.c` / `rtc.c`):
   ```c
   #include "pp_module.h"
   #include "pp_internal.h"
   #include "board_pins.h"                 // BOARD_HAS_* BEFORE the gate, or it reads as undefined
   #if CONFIG_PLANT_PUMP_ENABLE_FOO && defined(BOARD_HAS_FOO)
   ... driver + on_event/init ...
   const pp_module_t pp_mod_foo = { .name = "foo", .init = foo_init, .on_event = foo_on_event };
   #endif
   ```
2. Add `src/foo.c` to `CMakeLists.txt` `SRCS` (unconditional — the body self-gates), and any core
   IDF driver it needs to `PRIV_REQUIRES` (unreferenced drivers link nothing on other boards).
3. Add a `PLANT_PUMP_ENABLE_FOO` bool to `Kconfig` (default `y if PLANT_PUMP_BOARD_<hw>`), and the
   `BOARD_HAS_FOO` capability + pins to `board_pins.h` / `board.c` on the boards that wire it.
4. Add one gated line to the `pp_registry.c` array (and its `extern`), in the right band.

That's it — no `plant_pump.c` edit. The two-part gate `ENABLE_x && BOARD_HAS_x` keeps the "user
wants it" decision in Kconfig and the "hardware exists" decision in C (a macro can un-link a driver;
Kconfig can't).

## Rules of thumb

* **Board peripheral drivers stay in-tree**, not managed components: `idf_component.yml` dependency
  `rules:` gate on *target*, not board, so an Expansion-only managed driver couldn't be kept out of
  the bare-C6 build (same `esp32c6`). In-tree drivers cost nothing on boards that don't use them.
* **`init` is non-fatal** — the registry logs and continues. The only fatal init is the pump core,
  and it runs before the registry loop.
* **Don't wear out flash.** Buffer in RAM and persist in batches (see `sd.c`: RAM ring + batched
  fsync + rotation; and the NVS event log's debounced writes).
