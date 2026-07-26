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
#include "scheduler.h"
#include "status_led.h"
#include "button.h"
#include "nvs_store.h"
#include "zigbee_device.h"
#include "ir_blaster.h"
#include "event_log.h"
#include "pp_notify.h"

/* Log tag kept as "app" so boot logs stay byte-identical through the extraction; it is
 * renamed to "plant_pump" in the dedicated rename step. */
static const char *TAG = "app";

#define PLANT_PUMP_VERSION_STR "1.1.0"

static plant_pump_config_t s_cfg;

/* Non-critical subsystem init: log and CONTINUE on failure instead of aborting the whole
 * boot. A single dud peripheral (e.g. the status LED) must never brick the device into a
 * reboot loop — the pump safety core (pump_control_init) is the only hard requirement. */
#define TRY(call, what) do {                                                       \
        esp_err_t _e = (call);                                                     \
        if (_e != ESP_OK)                                                          \
            ESP_LOGE(TAG, "%s init failed: %s (continuing)", what, esp_err_to_name(_e)); \
    } while (0)

/* ---- callbacks wired between modules ---- */

/* Pump state changed (manual, zigbee, scheduler or a max-runtime cutoff). Reflect it
 * on the RGB LED and push it up to Home Assistant over Zigbee. */
static void on_pump_state(bool on, uint8_t flags)
{
    if (flags & (PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_SENSOR_FAULT)) {
        status_led_set(LED_STATE_DRYRUN);
    } else if (on) {
        status_led_set(LED_STATE_PUMPING);
    } else {
        status_led_set(scheduler_is_enabled() ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
    }
    event_log_add(on ? EVT_PUMP_ON : EVT_PUMP_OFF, flags);
    zigbee_report_pump(on, flags);   /* no-op until the stack is up */
}

/* Scheduler entered/left an auto-watering pulse (LED hint only; the pump callback
 * already handles the actual on/off reporting). */
static void on_sched_state(bool watering)
{
    event_log_add(watering ? EVT_AUTO_START : EVT_AUTO_STOP, 0);
    if (!pump_is_on()) {
        status_led_set(watering ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
    }
}

/* ---- internal notification seam (pp_notify.h) ----
 * Keeps scheduler.c / button.c transport-agnostic. Each wrapper forwards to exactly the
 * call it replaced, so behaviour is unchanged; a second transport (web UI) hooks in here. */

void pp_notify_moisture(int percent)
{
    zigbee_report_moisture(percent);
}

void pp_notify_auto(bool enabled)
{
    zigbee_report_auto(enabled);
}

void pp_request_factory_reset(void)
{
    zigbee_factory_reset();   /* leaves the network, erases zb storage, reboots */
}

/* ---- public API ---- */

const char *plant_pump_version(void)
{
    return PLANT_PUMP_VERSION_STR;
}

esp_err_t plant_pump_init(const plant_pump_config_t *cfg)
{
    s_cfg = cfg ? *cfg : (plant_pump_config_t)PLANT_PUMP_CONFIG_DEFAULT();

    /* 1. SAFETY FIRST — park both actuators OFF before anything else. */
    esp_err_t err = pump_control_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pump_control init failed: %s — refusing to continue",
                 esp_err_to_name(err));
        return err;                       /* the ONE fatal error */
    }

    /* 1b. Board bring-up: on the XIAO C6 this powers the RF switch + selects the
     *     antenna (mandatory before the radio); no-op on the M5NanoH2. */
    TRY(board_early_init(), "board");

    /* 2. Persistent settings. */
    if (s_cfg.init_nvs) {
        nvs_store_init();
    }
    pump_settings_load(&g_settings);
    ESP_LOGI(TAG, "settings: mode=%s max_runtime=%us auto=%d moisture=%d",
             g_settings.mode == PUMP_MODE_RELAY ? "relay" :
                 g_settings.mode == PUMP_MODE_TRANSISTOR ? "transistor" : "both",
             (unsigned)g_settings.max_runtime_s, g_settings.auto_enabled,
             g_settings.moisture_enabled);

    /* 2b. Persistent event log — records this boot + reset cause and dumps the stored
     *     history to the console (readable over Zigbee via cluster 0xFC00 attrs 0x000B..). */
    event_log_init();

    /* 3. Push settings into the control core. */
    pump_set_mode(g_settings.mode);
    pump_set_max_runtime_s(g_settings.max_runtime_s);
    pump_set_min_off_time_s(g_settings.min_off_time_s);

    /* 4. Status LED (shows boot / joining while the rest comes up). */
    TRY(status_led_init(), "status_led");
    status_led_set(LED_STATE_BOOT);

    /* 5. Soil-moisture sensor on the Grove pin the active mode doesn't drive. */
#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE
    if (g_settings.moisture_enabled) {
        moisture_set_calibration(g_settings.moist_raw_air, g_settings.moist_raw_water);
        moisture_set_enabled(true);
        TRY(moisture_init(), "moisture");
        moisture_on_mode_change(g_settings.mode);
    } else {
        moisture_set_enabled(false);
    }
#endif

    /* 6. Interval auto-watering loop (also does periodic moisture read + reporting +
     *    dry-run gating; the pump can only ever run through pump_run_for()). */
#if CONFIG_PLANT_PUMP_ENABLE_SCHEDULER
    TRY(scheduler_init(), "scheduler");
    scheduler_set_interval_s(g_settings.auto_interval_s);
    scheduler_set_duration_s(g_settings.auto_duration_s);
    scheduler_set_thresholds(g_settings.dry_threshold_pct, g_settings.wet_threshold_pct);
    scheduler_register_state_cb(on_sched_state);
    scheduler_set_enabled(g_settings.auto_enabled);
#endif

    /* 7. Physical button. */
    TRY(button_init(), "button");

    /* 7b. IR transmitter (optional; on-board IR LED, GPIO3). */
#if CONFIG_PLANT_PUMP_ENABLE_IR
    TRY(ir_blaster_init(), "ir");
#endif

    /* 8. Wire the pump state callback (LED + Zigbee reporting). */
    pump_register_state_cb(on_pump_state);

    return ESP_OK;
}

esp_err_t plant_pump_start(void)
{
    /* 9. Bring up the radio LAST. */
    status_led_set(LED_STATE_JOINING);
    TRY(zigbee_device_start(), "zigbee");

    /* Reaching here means init succeeded — confirm the image so the bootloader's
     * rollback watchdog (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) keeps it. A crash
     * before this point reverts to the previous slot, which is what we want for a
     * bad OTA image. No-op if the image isn't in the pending-verify state. */
    if (s_cfg.mark_app_valid) {
        esp_ota_mark_app_valid_cancel_rollback();
    }

    ESP_LOGI(TAG, "M5NanoH2 plant pump ready");
    return ESP_OK;
}

esp_err_t plant_pump_run(const plant_pump_config_t *cfg)
{
    esp_err_t err = plant_pump_init(cfg);
    if (err != ESP_OK) return err;
    return plant_pump_start();
}
