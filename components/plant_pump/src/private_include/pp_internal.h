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

/* Supported targets. board_pins.h only has a pin map for these two boards; on any other
 * target it would silently fall through to the M5NanoH2 branch and drive whatever GPIOs
 * happen to exist there — i.e. the wrong pins on someone's pump. The manifest's `targets:`
 * field does NOT catch this when the component is consumed via `override_path` (verified),
 * so enforce it here where it always holds. */
#if !defined(CONFIG_IDF_TARGET_ESP32H2) && !defined(CONFIG_IDF_TARGET_ESP32C6)
#  error "plant_pump supports esp32h2 (M5Stack NanoH2) and esp32c6 (Seeed XIAO ESP32-C6) only. " \
         "Porting to another board means adding its pin map — see board_pins.h."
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
