<!-- SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae> -->
# Modules

The firmware is a fixed **core** plus **modules** that are compiled in per-board and per-need. The
core (pump safety, watering engine, Zigbee, settings, event log, time) never changes when you add a
peripheral; a module plugs in as data.

## The contract (`zn_module.h`)

Each module exports one descriptor:

```c
typedef struct zn_module {
    const char *name;
    esp_err_t (*init)(void);                     // zignode_init() phase (pre-radio); NULL = none
    esp_err_t (*start)(void);                    // zignode_start() radio phase; NULL = none
    void      (*on_event)(const zn_event_t *ev); // broadcast subscriber; NULL = none
} zn_module_t;
```

* **`init`** runs in `zignode_init()`, after the pump is parked OFF (the CORE band).
* **`start`** runs in `zignode_start()`, when the radio comes up (the RADIO band — keep it late).
* **`on_event`** is called by `zn_broadcast()` for every event, in registry order. It runs in the
  pump-callback / esp_timer / engine / button contexts, so it **must be O(1) and non-blocking**
  (latch a value, enqueue, arm a one-shot). Anything touching the radio must be a no-op before the
  stack is up.

Events (`zn_event.h`): `ZN_EV_PUMP` (on/off + flags), `ZN_EV_SCHED`, `ZN_EV_MOISTURE`, `ZN_EV_AUTO`,
`ZN_EV_FACTORY_RESET`. Producers emit them via the pump/engine bridges and the `zn_notify_*` seam;
`web_ui` stays pull-based (it reads getters).

## The registry (`zn_registry.c`)

One explicit, ordered array of `const zn_module_t*`, each entry `#if`-guarded. Order is
**load-bearing**: the CORE band runs after the pump is safe, the RADIO band stays last. It is an
explicit array (not linker-section auto-collection) precisely so that ordering is a reviewable
decision and a disabled module can't be silently dropped by `--gc-sections`.

## Adding a module (e.g. a new sensor)

1. Write `src/foo.c` following the existing shape (see `beeper.c` / `rtc.c`):
   ```c
   #include "zn_module.h"
   #include "zn_internal.h"
   #include "board_pins.h"                 // BOARD_HAS_* BEFORE the gate, or it reads as undefined
   #if CONFIG_ZIGNODE_ENABLE_FOO && defined(BOARD_HAS_FOO)
   ... driver + on_event/init ...
   const zn_module_t zn_mod_foo = { .name = "foo", .init = foo_init, .on_event = foo_on_event };
   #endif
   ```
2. Add `src/foo.c` to `CMakeLists.txt` `SRCS` (unconditional — the body self-gates), and any core
   IDF driver it needs to `PRIV_REQUIRES` (unreferenced drivers link nothing on other boards).
3. Add a `ZIGNODE_ENABLE_FOO` bool to `Kconfig` (default `y if ZIGNODE_BOARD_<hw>`), and the
   `BOARD_HAS_FOO` capability + pins to `board_pins.h` / `board.c` on the boards that wire it.
4. Add one gated line to the `zn_registry.c` array (and its `extern`), in the right band.

That's it — no `zignode.c` edit. The two-part gate `ENABLE_x && BOARD_HAS_x` keeps the "user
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
