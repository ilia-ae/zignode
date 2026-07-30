/*
 * zn_registry.c — THE ordered module list, the event broadcast, and the producer bridges.
 *
 * This is the single place that knows the set and order of modules. zignode.c used to hand-
 * wire each one (init calls + on_pump_state/on_sched_state/zn_notify_* fan-out); that wiring now
 * lives here as data. See zn_module.h / zn_event.h / docs/MODULES.md.
 *
 * Migration is staged: this revision owns the EVENT BROADCAST (so multiple modules react to one
 * event) while zignode.c still drives init/start explicitly in its safety-critical order.
 * zn_registry_init_all()/start_all() are implemented and ready for the next stage, which moves
 * the module init/start calls into the array.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_notify.h"
#include "zn_internal.h"
#include "board_pins.h"        /* BOARD_HAS_* capability macros for the peripheral gates */
#include "esp_log.h"

static const char *TAG = "zn_reg";

/* Every module file exports one of these. */
extern const zn_module_t zn_mod_event_log;
extern const zn_module_t zn_mod_status_led;
#if CONFIG_ZIGNODE_ENABLE_MOISTURE
extern const zn_module_t zn_mod_moisture;
#endif
#if CONFIG_ZIGNODE_ENABLE_SCHEDULER
extern const zn_module_t zn_mod_watering_engine;
#endif
extern const zn_module_t zn_mod_button;
#if CONFIG_ZIGNODE_ENABLE_IR
extern const zn_module_t zn_mod_ir;
#endif
#if CONFIG_ZIGNODE_ENABLE_RTC && defined(BOARD_HAS_RTC)
extern const zn_module_t zn_mod_rtc;
#endif
#if CONFIG_ZIGNODE_ENABLE_OLED && defined(BOARD_HAS_OLED)
extern const zn_module_t zn_mod_oled;
#endif
#if CONFIG_ZIGNODE_ENABLE_SCROLL && defined(BOARD_HAS_I2C)
extern const zn_module_t zn_mod_scroll;
#endif
/* Its own gate rather than a line inside the OLED one: ENV Pro is a sensor that reports over
 * Zigbee and the web panel, so it is perfectly usable on a board whose display is turned off —
 * and sharing the display's gate would make that combination fail to compile, not fail to run. */
#if CONFIG_ZIGNODE_ENABLE_ENVPRO && defined(BOARD_HAS_I2C)
extern const zn_module_t zn_mod_envpro;
#endif
/* Gated on the port ROLE rather than a BOARD_HAS_*: what D6/D7 are is a config choice, not a
 * board fact, and the pin symbols only exist while the port is in UART mode. */
#if CONFIG_ZIGNODE_ENABLE_ASR && CONFIG_ZIGNODE_PORT2_UART
extern const zn_module_t zn_mod_asr;
#endif
#if CONFIG_ZIGNODE_ENABLE_BEEPER && defined(BOARD_HAS_BUZZER)
extern const zn_module_t zn_mod_beeper;
#endif
#if CONFIG_ZIGNODE_ENABLE_SD && defined(BOARD_HAS_SD)
extern const zn_module_t zn_mod_sd;
#endif
extern const zn_module_t zn_mod_zigbee;
extern const zn_module_t zn_mod_time;
extern const zn_module_t zn_mod_health;
extern const zn_module_t zn_mod_wifi;
extern const zn_module_t zn_mod_ota_guard;

/* ============================================================================================
 * THE registry. Order is load-bearing (docs/DESIGN.md §2): the CORE band runs in
 * zignode_init() AFTER the pump is parked OFF; the RADIO band runs in zignode_start() and
 * MUST stay last. .init modules run in zn_registry_init_all(); .start modules in _start_all().
 * Adding a peripheral = new file + descriptor + one #if-guarded line here + a Kconfig gate.
 * ==========================================================================================*/
static const zn_module_t *const s_modules[] = {
    /* ---- CORE band (pre-radio, .init) ---- */
    &zn_mod_event_log,          /* record this boot first                    */
    &zn_mod_status_led,         /* board-capability-selected LED backend     */
#if CONFIG_ZIGNODE_ENABLE_MOISTURE
    &zn_mod_moisture,
#endif
#if CONFIG_ZIGNODE_ENABLE_SCHEDULER
    &zn_mod_watering_engine,
#endif
    &zn_mod_button,
#if CONFIG_ZIGNODE_ENABLE_IR
    &zn_mod_ir,
#endif
#if CONFIG_ZIGNODE_ENABLE_RTC && defined(BOARD_HAS_RTC)
    &zn_mod_rtc,                /* seed the wall clock from the coin cell before OLED/SD use it */
#endif
#if CONFIG_ZIGNODE_ENABLE_OLED && defined(BOARD_HAS_OLED)
    &zn_mod_oled,
#endif
#if CONFIG_ZIGNODE_ENABLE_SCROLL && defined(BOARD_HAS_I2C)
    &zn_mod_scroll,          /* after oled: it pages the display, so that must exist first */
#endif
#if CONFIG_ZIGNODE_ENABLE_ENVPRO && defined(BOARD_HAS_I2C)
    &zn_mod_envpro,          /* ENV Pro (BME688): a plain sensor, no ordering needs of its own */
#endif
#if CONFIG_ZIGNODE_ENABLE_ASR && CONFIG_ZIGNODE_PORT2_UART
    &zn_mod_asr,             /* voice: after oled, since a heard word pages the display */
#endif
#if CONFIG_ZIGNODE_ENABLE_BEEPER && defined(BOARD_HAS_BUZZER)
    &zn_mod_beeper,
#endif
#if CONFIG_ZIGNODE_ENABLE_SD && defined(BOARD_HAS_SD)
    &zn_mod_sd,
#endif
    /* ---- RADIO band (.start, MUST be last) ---- */
    &zn_mod_zigbee,
    &zn_mod_time,
    &zn_mod_health,
    &zn_mod_wifi,
    &zn_mod_ota_guard,
};
#define N_MODULES (sizeof s_modules / sizeof s_modules[0])

void zn_registry_init_all(void)
{
    for (size_t i = 0; i < N_MODULES; i++) {
        if (!s_modules[i]->init) continue;
        esp_err_t e = s_modules[i]->init();
        if (e != ESP_OK)
            ESP_LOGE(TAG, "%s init failed: %s (continuing)", s_modules[i]->name, esp_err_to_name(e));
    }
}

esp_err_t zn_registry_start_all(void)
{
    for (size_t i = 0; i < N_MODULES; i++) {
        if (!s_modules[i]->start) continue;
        esp_err_t e = s_modules[i]->start();
        if (e != ESP_OK)
            ESP_LOGE(TAG, "%s start failed: %s (continuing)", s_modules[i]->name, esp_err_to_name(e));
    }
    return ESP_OK;
}

void zn_broadcast(const zn_event_t *ev)
{
    for (size_t i = 0; i < N_MODULES; i++)
        if (s_modules[i]->on_event) s_modules[i]->on_event(ev);
}

/* ---- bridges: feed the pump/engine single-slot callbacks into the broadcast ---- */

void zn_pump_bridge(bool on, uint8_t flags)
{
    zn_broadcast(&(zn_event_t){ .type = ZN_EV_PUMP, .pump = { .on = on, .flags = flags } });
}

void zn_sched_bridge(bool watering)
{
    zn_broadcast(&(zn_event_t){ .type = ZN_EV_SCHED, .sched = { .watering = watering } });
}

/* ---- zn_notify.h seam: transport-agnostic producers fold into the same broadcast ---- */

void zn_notify_moisture(int percent)
{
    zn_broadcast(&(zn_event_t){ .type = ZN_EV_MOISTURE, .moisture = { .percent = percent } });
}

void zn_notify_auto(bool enabled)
{
    zn_broadcast(&(zn_event_t){ .type = ZN_EV_AUTO, .automation = { .enabled = enabled } });
}

void zn_request_factory_reset(void)
{
    zn_broadcast(&(zn_event_t){ .type = ZN_EV_FACTORY_RESET });
}
