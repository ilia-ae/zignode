/*
 * pp_registry.c — THE ordered module list, the event broadcast, and the producer bridges.
 *
 * This is the single place that knows the set and order of modules. plant_pump.c used to hand-
 * wire each one (init calls + on_pump_state/on_sched_state/pp_notify_* fan-out); that wiring now
 * lives here as data. See pp_module.h / pp_event.h / docs/MODULES.md.
 *
 * Migration is staged: this revision owns the EVENT BROADCAST (so multiple modules react to one
 * event) while plant_pump.c still drives init/start explicitly in its safety-critical order.
 * pp_registry_init_all()/start_all() are implemented and ready for the next stage, which moves
 * the module init/start calls into the array.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "pp_module.h"
#include "pp_notify.h"
#include "pp_internal.h"
#include "board_pins.h"        /* BOARD_HAS_* capability macros for the peripheral gates */
#include "esp_log.h"

static const char *TAG = "pp_reg";

/* Every module file exports one of these. */
extern const pp_module_t pp_mod_event_log;
extern const pp_module_t pp_mod_status_led;
#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE
extern const pp_module_t pp_mod_moisture;
#endif
#if CONFIG_PLANT_PUMP_ENABLE_SCHEDULER
extern const pp_module_t pp_mod_watering_engine;
#endif
extern const pp_module_t pp_mod_button;
#if CONFIG_PLANT_PUMP_ENABLE_IR
extern const pp_module_t pp_mod_ir;
#endif
#if CONFIG_PLANT_PUMP_ENABLE_RTC && defined(BOARD_HAS_RTC)
extern const pp_module_t pp_mod_rtc;
#endif
#if CONFIG_PLANT_PUMP_ENABLE_OLED && defined(BOARD_HAS_OLED)
extern const pp_module_t pp_mod_oled;
#endif
#if CONFIG_PLANT_PUMP_ENABLE_BEEPER && defined(BOARD_HAS_BUZZER)
extern const pp_module_t pp_mod_beeper;
#endif
#if CONFIG_PLANT_PUMP_ENABLE_SD && defined(BOARD_HAS_SD)
extern const pp_module_t pp_mod_sd;
#endif
extern const pp_module_t pp_mod_zigbee;
extern const pp_module_t pp_mod_time;
extern const pp_module_t pp_mod_health;
extern const pp_module_t pp_mod_wifi;
extern const pp_module_t pp_mod_ota_guard;

/* ============================================================================================
 * THE registry. Order is load-bearing (docs/DESIGN.md §2): the CORE band runs in
 * plant_pump_init() AFTER the pump is parked OFF; the RADIO band runs in plant_pump_start() and
 * MUST stay last. .init modules run in pp_registry_init_all(); .start modules in _start_all().
 * Adding a peripheral = new file + descriptor + one #if-guarded line here + a Kconfig gate.
 * ==========================================================================================*/
static const pp_module_t *const s_modules[] = {
    /* ---- CORE band (pre-radio, .init) ---- */
    &pp_mod_event_log,          /* record this boot first                    */
    &pp_mod_status_led,         /* board-capability-selected LED backend     */
#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE
    &pp_mod_moisture,
#endif
#if CONFIG_PLANT_PUMP_ENABLE_SCHEDULER
    &pp_mod_watering_engine,
#endif
    &pp_mod_button,
#if CONFIG_PLANT_PUMP_ENABLE_IR
    &pp_mod_ir,
#endif
#if CONFIG_PLANT_PUMP_ENABLE_RTC && defined(BOARD_HAS_RTC)
    &pp_mod_rtc,                /* seed the wall clock from the coin cell before OLED/SD use it */
#endif
#if CONFIG_PLANT_PUMP_ENABLE_OLED && defined(BOARD_HAS_OLED)
    &pp_mod_oled,
#endif
#if CONFIG_PLANT_PUMP_ENABLE_BEEPER && defined(BOARD_HAS_BUZZER)
    &pp_mod_beeper,
#endif
#if CONFIG_PLANT_PUMP_ENABLE_SD && defined(BOARD_HAS_SD)
    &pp_mod_sd,
#endif
    /* ---- RADIO band (.start, MUST be last) ---- */
    &pp_mod_zigbee,
    &pp_mod_time,
    &pp_mod_health,
    &pp_mod_wifi,
    &pp_mod_ota_guard,
};
#define N_MODULES (sizeof s_modules / sizeof s_modules[0])

void pp_registry_init_all(void)
{
    for (size_t i = 0; i < N_MODULES; i++) {
        if (!s_modules[i]->init) continue;
        esp_err_t e = s_modules[i]->init();
        if (e != ESP_OK)
            ESP_LOGE(TAG, "%s init failed: %s (continuing)", s_modules[i]->name, esp_err_to_name(e));
    }
}

esp_err_t pp_registry_start_all(void)
{
    for (size_t i = 0; i < N_MODULES; i++) {
        if (!s_modules[i]->start) continue;
        esp_err_t e = s_modules[i]->start();
        if (e != ESP_OK)
            ESP_LOGE(TAG, "%s start failed: %s (continuing)", s_modules[i]->name, esp_err_to_name(e));
    }
    return ESP_OK;
}

void pp_broadcast(const pp_event_t *ev)
{
    for (size_t i = 0; i < N_MODULES; i++)
        if (s_modules[i]->on_event) s_modules[i]->on_event(ev);
}

/* ---- bridges: feed the pump/engine single-slot callbacks into the broadcast ---- */

void pp_pump_bridge(bool on, uint8_t flags)
{
    pp_broadcast(&(pp_event_t){ .type = PP_EV_PUMP, .pump = { .on = on, .flags = flags } });
}

void pp_sched_bridge(bool watering)
{
    pp_broadcast(&(pp_event_t){ .type = PP_EV_SCHED, .sched = { .watering = watering } });
}

/* ---- pp_notify.h seam: transport-agnostic producers fold into the same broadcast ---- */

void pp_notify_moisture(int percent)
{
    pp_broadcast(&(pp_event_t){ .type = PP_EV_MOISTURE, .moisture = { .percent = percent } });
}

void pp_notify_auto(bool enabled)
{
    pp_broadcast(&(pp_event_t){ .type = PP_EV_AUTO, .automation = { .enabled = enabled } });
}

void pp_request_factory_reset(void)
{
    pp_broadcast(&(pp_event_t){ .type = PP_EV_FACTORY_RESET });
}
