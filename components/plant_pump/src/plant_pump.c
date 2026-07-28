/*
 * plant_pump.c — component lifecycle + inter-module wiring.
 *
 * This is the former app_main body, moved verbatim. Startup order is load-bearing
 * (docs/DESIGN.md §2): the pump is forced to a safe OFF state BEFORE NVS, the radio, or
 * any other subsystem comes up. Everything the pump can be turned on by (Zigbee, button,
 * scheduler) is started only afterwards.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "plant_pump.h"

#include "sdkconfig.h"
#include "pp_internal.h"
#include "esp_log.h"
#include "esp_ota_ops.h"

#include "app_config.h"
#include "board_pins.h"
#include "board.h"
#include "pump_control.h"
#include "moisture.h"
#include "status_led.h"
#include "button.h"
#include "nvs_store.h"
#include "zigbee_device.h"
#include "ir_blaster.h"
#include "event_log.h"
#include "ota_guard.h"
#include "wifi_window.h"
#include "time_source.h"
#include "sys_health.h"
#include "pp_notify.h"
#include "pp_module.h"
#include "watering_program.h"
#include "watering_engine.h"

/* Log tag kept as "app" so boot logs stay byte-identical through the extraction; it is
 * renamed to "plant_pump" in the dedicated rename step. */
static const char *TAG = "app";

#define PLANT_PUMP_VERSION_STR "2.0.0"

static plant_pump_config_t s_cfg;

/* Non-critical subsystem init: log and CONTINUE on failure instead of aborting the whole
 * boot. A single dud peripheral (e.g. the status LED) must never brick the device into a
 * reboot loop — the pump safety core (pp_pump_control_init) is the only hard requirement. */
#define TRY(call, what) do {                                                       \
        esp_err_t _e = (call);                                                     \
        if (_e != ESP_OK)                                                          \
            ESP_LOGE(TAG, "%s init failed: %s (continuing)", what, esp_err_to_name(_e)); \
    } while (0)

/* ---- inter-module wiring ----
 * The pump/engine state callbacks and the pp_notify_* seam are no longer fanned out by hand here.
 * They feed pp_broadcast() (pp_registry.c), and each consumer — status_led, event_log, zigbee,
 * and future oled/beeper — reacts in its own on_event. plant_pump.c only arms the bridges (below),
 * once every core module has initialised, so no broadcast fires into a half-built device. */

/* ---- public API ---- */

const char *plant_pump_version(void)
{
    return PLANT_PUMP_VERSION_STR;
}

/* The radio-phase modules (zigbee, ota_guard) read the boot config from here in their .start,
 * rather than having it threaded through the registry. */
const plant_pump_config_t *pp_app_cfg(void) { return &s_cfg; }

esp_err_t plant_pump_init(const plant_pump_config_t *cfg)
{
    s_cfg = cfg ? *cfg : (plant_pump_config_t)PLANT_PUMP_CONFIG_DEFAULT();

    /* 1. SAFETY FIRST — park both actuators OFF before anything else. The ONE fatal init:
     *    the registry loop below never runs until the pump is known-safe. */
    esp_err_t err = pp_pump_control_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pump_control init failed: %s — refusing to continue", esp_err_to_name(err));
        return err;
    }

    /* 1b. Board bring-up: on the XIAO C6 this powers the RF switch + selects the antenna
     *     (mandatory before the radio); no-op on the M5NanoH2. */
    TRY(pp_board_early_init(), "board");

    /* 2. Persistent settings + rule model, then push the settings into the safety core. */
    if (s_cfg.init_nvs) pp_nvs_store_init();
    pp_pump_settings_load(pp_settings());
    ESP_LOGI(TAG, "settings: mode=%s max_runtime=%us auto=%d moisture=%d",
             pp_settings()->mode == PUMP_MODE_RELAY ? "relay" :
                 pp_settings()->mode == PUMP_MODE_TRANSISTOR ? "transistor" : "both",
             (unsigned)pp_settings()->max_runtime_s, pp_settings()->auto_enabled,
             pp_settings()->moisture_enabled);
    TRY(pp_wp_init(pp_settings()), "watering_program");
    pp_pump_set_mode(pp_settings()->mode);
    pp_pump_set_max_runtime_s(pp_settings()->max_runtime_s);
    pp_pump_set_min_off_time_s(pp_settings()->min_off_time_s);

    /* 3. CORE-band modules, in registry order (event_log, status_led, moisture, watering_engine,
     *    button, ir). Each carries its own settings glue; see pp_registry.c. */
    pp_registry_init_all();

    /* 4. Arm the bridges LAST — pump/engine transitions now fan out via pp_broadcast() to every
     *    module's on_event. After every core module exists, so none sees an event mid-init. */
    pp_pump_register_state_cb(pp_pump_bridge);
#if CONFIG_PLANT_PUMP_ENABLE_SCHEDULER
    pp_we_register_state_cb(pp_sched_bridge);
#endif
    return ESP_OK;
}

esp_err_t plant_pump_start(void)
{
    /* 5. RADIO band LAST, in registry order (zigbee, time, health, wifi, ota_guard): Zigbee
     *    first so Wi-Fi coexistence is negotiated around an established stack, and the OTA health
     *    gate (which reads pp_app_cfg() itself) after. */
    pp_status_led_set(LED_STATE_JOINING);
    esp_err_t err = pp_registry_start_all();
    ESP_LOGI(TAG, "plant pump ready");
    return err;
}

esp_err_t plant_pump_run(const plant_pump_config_t *cfg)
{
    esp_err_t err = plant_pump_init(cfg);
    if (err != ESP_OK) return err;
    return plant_pump_start();
}
