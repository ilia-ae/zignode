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
#include "watering_program.h"
#include "watering_engine.h"

/* Log tag kept as "app" so boot logs stay byte-identical through the extraction; it is
 * renamed to "plant_pump" in the dedicated rename step. */
static const char *TAG = "app";

#define PLANT_PUMP_VERSION_STR "1.1.0"

static plant_pump_config_t s_cfg;

/* Non-critical subsystem init: log and CONTINUE on failure instead of aborting the whole
 * boot. A single dud peripheral (e.g. the status LED) must never brick the device into a
 * reboot loop — the pump safety core (pp_pump_control_init) is the only hard requirement. */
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
        pp_status_led_set(LED_STATE_DRYRUN);
    } else if (on) {
        pp_status_led_set(LED_STATE_PUMPING);
    } else {
        pp_status_led_set(pp_we_is_enabled() ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
    }
    pp_event_log_add(on ? EVT_PUMP_ON : EVT_PUMP_OFF, flags);
    pp_zigbee_report_pump(on, flags);   /* no-op until the stack is up */
}

/* Scheduler entered/left an auto-watering pulse (LED hint only; the pump callback
 * already handles the actual on/off reporting). */
static void on_sched_state(bool watering)
{
    pp_event_log_add(watering ? EVT_AUTO_START : EVT_AUTO_STOP, 0);
    if (!pp_pump_is_on()) {
        pp_status_led_set(watering ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
    }
}

/* ---- internal notification seam (pp_notify.h) ----
 * Keeps scheduler.c / button.c transport-agnostic. Each wrapper forwards to exactly the
 * call it replaced, so behaviour is unchanged; a second transport (web UI) hooks in here. */

void pp_notify_moisture(int percent)
{
    pp_zigbee_report_moisture(percent);
}

void pp_notify_auto(bool enabled)
{
    pp_zigbee_report_auto(enabled);

    /* Also repaint the LED. Every path that flips the automation master switch — the button's
     * double-press, an EP11 write from Home Assistant, the engine itself — comes through here,
     * and until this was added only the *pump* callback ever refreshed the LED. Switching
     * automation off therefore left the "waiting to water" blip running until the pump next
     * changed state, which reads as "the device is doing something" when it is idle.
     * Never overrides a live run: PUMPING wins while the pump is on. */
    if (!pp_pump_is_on()) {
        pp_status_led_set(enabled ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
    }
}

void pp_request_factory_reset(void)
{
    pp_zigbee_factory_reset();   /* leaves the network, erases zb storage, reboots */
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
    esp_err_t err = pp_pump_control_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pump_control init failed: %s — refusing to continue",
                 esp_err_to_name(err));
        return err;                       /* the ONE fatal error */
    }

    /* 1b. Board bring-up: on the XIAO C6 this powers the RF switch + selects the
     *     antenna (mandatory before the radio); no-op on the M5NanoH2. */
    TRY(pp_board_early_init(), "board");

    /* 2. Persistent settings. */
    if (s_cfg.init_nvs) {
        pp_nvs_store_init();
    }
    pp_pump_settings_load(pp_settings());
    ESP_LOGI(TAG, "settings: mode=%s max_runtime=%us auto=%d moisture=%d",
             pp_settings()->mode == PUMP_MODE_RELAY ? "relay" :
                 pp_settings()->mode == PUMP_MODE_TRANSISTOR ? "transistor" : "both",
             (unsigned)pp_settings()->max_runtime_s, pp_settings()->auto_enabled,
             pp_settings()->moisture_enabled);

    /* 2a. Watering program (the rule engine's data model). On first boot after the
     *     upgrade this migrates the legacy interval settings into rule 0 and leaves it
     *     DISABLED — a fresh or migrated device waters nothing until programmed. */
    TRY(pp_wp_init(pp_settings()), "watering_program");

    /* 2b. Persistent event log — records this boot + reset cause and dumps the stored
     *     history to the console (readable over Zigbee via cluster 0xFC00 attrs 0x000B..). */
    pp_event_log_init();

    /* 3. Push settings into the control core. */
    pp_pump_set_mode(pp_settings()->mode);
    pp_pump_set_max_runtime_s(pp_settings()->max_runtime_s);
    pp_pump_set_min_off_time_s(pp_settings()->min_off_time_s);

    /* 4. Status LED (shows boot / joining while the rest comes up). */
    TRY(pp_status_led_init(), "status_led");
    pp_status_led_set(LED_STATE_BOOT);

    /* 5. Soil-moisture sensor on the Grove pin the active mode doesn't drive. */
#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE
    if (pp_settings()->moisture_enabled) {
        pp_moisture_set_calibration(pp_settings()->moist_raw_air, pp_settings()->moist_raw_water);
        pp_moisture_set_enabled(true);
        TRY(pp_moisture_init(), "moisture");
        pp_moisture_on_mode_change(pp_settings()->mode);
    } else {
        pp_moisture_set_enabled(false);
    }
#endif

    /* 6. Watering engine: evaluates the programmable rules (and does the periodic
     *    moisture read + report + dry-run gating the old scheduler did). The pump can
     *    only ever run through pp_pump_run_for(), so every safety gate still applies. */
#if CONFIG_PLANT_PUMP_ENABLE_SCHEDULER
    TRY(pp_we_init(), "watering_engine");
    pp_we_register_state_cb(on_sched_state);
    pp_we_set_enabled(pp_settings()->auto_enabled && pp_wp_automation_enabled());
#endif

    /* 7. Physical button. */
    TRY(pp_button_init(), "button");

    /* 7b. IR transmitter (optional; on-board IR LED, GPIO3). */
#if CONFIG_PLANT_PUMP_ENABLE_IR
    TRY(pp_ir_blaster_init(), "ir");
#endif

    /* 8. Wire the pump state callback (LED + Zigbee reporting). */
    pp_pump_register_state_cb(on_pump_state);

    return ESP_OK;
}

esp_err_t plant_pump_start(void)
{
    /* 9. Bring up the radio LAST. */
    pp_status_led_set(LED_STATE_JOINING);
    const pp_zb_identity_t id = {
        .manufacturer     = s_cfg.manufacturer,
        .model            = s_cfg.model,
        .sw_build_id      = s_cfg.sw_build_id,
        .ota_manufacturer = s_cfg.ota_manufacturer,
        .ota_image_type   = s_cfg.ota_image_type,
        .ota_file_version = s_cfg.ota_file_version,
        .channel_mask     = s_cfg.zb_channel_mask,
    };
    TRY(pp_zigbee_device_start(&id), "zigbee");

    /* 9b. Wall clock. Both providers are armed here: SNTP needs Wi-Fi (started below) and the
     *     Zigbee poll needs the stack (started above), so this sits between them. */
    TRY(pp_time_init(), "time");
    TRY(pp_health_init(), "health");

    /* 10. Wi-Fi, if this board has any, AFTER Zigbee — the two share one radio, so the
     * Zigbee stack gets to establish itself first and coexistence is negotiated around it.
     * This does not switch the radio on: it stays down until a maintenance window is opened
     * (or immediately, if the build asked for always-on). */
    TRY(pp_wifi_init(), "wifi");

    /* Hand the new-image decision to the health gate rather than confirming here. Reaching
     * the end of init proves almost nothing — a bad image reaches it too — so the gate waits
     * for the pump to be parked, Zigbee to have joined, and some uptime, with a fallback for
     * a coordinator that is simply switched off. No-op unless this image is pending verify. */
    if (s_cfg.mark_app_valid) {
        esp_err_t gerr = pp_ota_guard_start();
        if (gerr != ESP_OK) {
            /* The gate could not arm, so nothing would ever confirm the image and the next
             * reboot would revert it. Confirm now: a working image we cannot supervise beats
             * a rollback loop. */
            ESP_LOGE(TAG, "ota guard failed to arm (%s) — confirming the image directly",
                     esp_err_to_name(gerr));
            esp_ota_mark_app_valid_cancel_rollback();
        }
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
