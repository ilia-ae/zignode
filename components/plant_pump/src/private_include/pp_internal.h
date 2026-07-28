/*
 * pp_internal.h — component-private invariants, included by every plant_pump source file.
 *
 * Its whole job is to fail the BUILD instead of failing silently. A missing or renamed
 * Kconfig symbol makes every `#if CONFIG_PLANT_PUMP_*` evaluate to 0, which would quietly
 * drop the event log, the config cluster, the scheduler or OTA from a perfectly clean
 * build. The sentinel below turns that into a compile error.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "sdkconfig.h"
#include "plant_pump.h"

/* The application's boot config (identity, OTA fields, mark_app_valid), owned by plant_pump.c.
 * The radio-phase modules (zigbee, ota_guard) read it in their .start instead of having it
 * threaded through the registry. Valid after plant_pump_init(). */
const plant_pump_config_t *pp_app_cfg(void);

#if !defined(CONFIG_PLANT_PUMP_KCONFIG_PRESENT)
#  error "plant_pump: the component Kconfig is not visible. Every CONFIG_PLANT_PUMP_* would " \
         "silently read as 0. Run 'idf.py fullclean' (stale sdkconfig) and make sure " \
         "components/plant_pump/Kconfig is part of the build."
#endif

/* A board MUST be selected. board_pins.h only has a pin map per board choice; without one it
 * would have no PIN_* at all (now a hard #error there) rather than silently driving the wrong
 * GPIOs on someone's pump. Board selection is decoupled from the chip target (one chip can host
 * more than one board), so enforce the BOARD symbol here — the manifest's `targets:` field does
 * NOT catch this when the component is consumed via `override_path` (verified). */
#if !defined(CONFIG_PLANT_PUMP_BOARD_M5NANOH2) && !defined(CONFIG_PLANT_PUMP_BOARD_XIAO_C6) && \
    !defined(CONFIG_PLANT_PUMP_BOARD_XIAO_C6_EXP) && !defined(CONFIG_PLANT_PUMP_BOARD_CUSTOM)
#  error "plant_pump: select a board via CONFIG_PLANT_PUMP_BOARD_* (menuconfig) — see board_pins.h."
#endif

/* The Zigbee stack is a hard dependency of this component today. Catch a missing/incomplete
 * stack configuration at build time rather than as a mysterious link or runtime failure. */
#if !defined(CONFIG_ZB_ENABLED)
#  error "plant_pump: set CONFIG_ZB_ENABLED=y (see the component README)."
#endif
#if !defined(CONFIG_ZB_ZCZR) && !defined(CONFIG_ZB_ZED)
#  error "plant_pump: pick a Zigbee role — CONFIG_ZB_ZCZR=y (Router, recommended for a " \
         "mains-powered pump) or CONFIG_ZB_ZED=y (sleepy End Device)."
#endif
