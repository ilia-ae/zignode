/*
 * moisture.c — soil-moisture ADC on the Grove pin the active pump mode does NOT drive.
 *
 *   relay mode      -> pump drives G2, so moisture reads G1 (ADC1_CH0)
 *   transistor mode -> pump drives G1, so moisture reads G2 (ADC1_CH1)
 *
 * Capacitive sensor: HIGH raw when dry, LOW raw when wet -> the raw->% map is INVERTED
 * around two field-calibrated points (raw_air ~ dry ~ 0 %, raw_water ~ wet ~ 100 %).
 * See docs/DESIGN.md §1 (the 2-pin constraint) and §3 (EP13 humidity reporting).
 *
 * ADC oneshot + curve-fitting calibration usage is adapted from the Apache-2.0 example
 * esp-idf/examples/peripherals/adc/oneshot_read (see THIRD_PARTY_NOTICES). Everything
 * else — free-pin selection, mode-change re-point + collision disable, the inverted
 * raw->% mapping and fail-safe fault handling — is our own.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "moisture.h"
#include "sdkconfig.h"
#include "pp_internal.h"

#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE

#include "board.h"
#include "app_config.h"
#include "pump_control.h"

#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

static const char *TAG = "moisture";

static adc_oneshot_unit_handle_t s_adc;            /* ADC1 oneshot unit (created once)  */
static adc_channel_t             s_channel;        /* currently-configured channel      */
static bool                      s_channel_ready;  /* false while re-pointing / on clash */
static bool                      s_enabled     = DEFAULT_MOISTURE_ENABLED;
static bool                      s_ok;             /* last read was present + in range   */
static uint16_t                  s_last_raw;       /* last averaged raw (diagnostics)    */
static uint16_t                  s_raw_air     = DEFAULT_MOIST_RAW_AIR;
static uint16_t                  s_raw_water   = DEFAULT_MOIST_RAW_WATER;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
static adc_cali_handle_t         s_cali;           /* optional raw->mV (diagnostics only) */
static bool                      s_cali_ok;
#endif

/* ---- mode -> pin/channel mapping (the whole 2-pin trick lives here) ---- */

static adc_channel_t chan_for_mode(pump_mode_t m)
{
    return (m == PUMP_MODE_RELAY) ? pp_board()->adc_ch_transistor : pp_board()->adc_ch_relay;
}
static gpio_num_t moist_gpio_for_mode(pump_mode_t m)
{
    return (m == PUMP_MODE_RELAY) ? pp_board()->pump_transistor : pp_board()->pump_relay;
}
static gpio_num_t pump_gpio_for_mode(pump_mode_t m)
{
    return (m == PUMP_MODE_RELAY) ? pp_board()->pump_relay : pp_board()->pump_transistor;
}

/* ---- optional curve-fit calibration (percent is raw-based; this is only for the mV log) ---- */

static void cali_delete(void)
{
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (s_cali) {
        adc_cali_delete_scheme_curve_fitting(s_cali);
        s_cali = NULL;
    }
    s_cali_ok = false;
#endif
}

static void cali_create(adc_channel_t chan)
{
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cfg = {
        .unit_id  = pp_board()->adc_unit,
        .chan     = chan,
        .atten    = pp_board()->adc_atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_cali_ok = (adc_cali_create_scheme_curve_fitting(&cfg, &s_cali) == ESP_OK);
#else
    (void)chan;
#endif
}

/* Point the ADC at the Grove pin the given mode does NOT drive, (re)configuring the
 * channel + calibration. If that pin is the pin the active mode DOES drive (both
 * actuators wired -> no free pin), moisture is disabled and a warning is logged. */
static void configure_channel_for_mode(pump_mode_t mode)
{
    s_channel_ready = false;   /* block reads while we re-point the pad */

    if (mode == PUMP_MODE_BOTH) {
        /* BOTH drivers active -> both Grove pins are pump outputs, no free ADC pin. */
        ESP_LOGW(TAG, "pump mode BOTH drives both Grove pins — moisture sensor disabled");
        s_enabled = false;
        s_ok = false;
        cali_delete();
        return;
    }

    gpio_num_t moist_gpio = moist_gpio_for_mode(mode);
    gpio_num_t pump_gpio  = pump_gpio_for_mode(mode);

    if (moist_gpio == pump_gpio) {
        /* Should never happen on this board (the two roles always use opposite pins),
         * but if both actuators are wired the free pin is gone -> fail safe: disable. */
        ESP_LOGW(TAG, "moisture pin GPIO%d == active pump pin — disabling moisture "
                      "(both actuators wired / no free Grove pin?)", (int)moist_gpio);
        s_enabled = false;
        s_ok = false;
        cali_delete();
        return;
    }

    /* adc_oneshot_config_channel repurposes the pad to an analog ADC input, taking it
     * away from pump_control's digital-output parking on the *inactive* mode pin — safe
     * because pp_moisture_init() runs after pp_pump_control_init() and only ever claims the
     * pin the active mode does not drive. */
    adc_oneshot_chan_cfg_t cfg = {
        .atten    = pp_board()->adc_atten,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    adc_channel_t chan = chan_for_mode(mode);
    esp_err_t err = adc_oneshot_config_channel(s_adc, chan, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel(ch%d) failed: %s", (int)chan, esp_err_to_name(err));
        cali_delete();
        return;
    }

    s_channel = chan;
    cali_delete();
    cali_create(chan);
    s_channel_ready = true;

    ESP_LOGI(TAG, "reading %s (GPIO%d, ADC1_CH%d)",
             mode == PUMP_MODE_RELAY ? "G1" : "G2", (int)moist_gpio, (int)chan);
}

/* Clamp the inverted capacitive map: dry(raw_air)->0 %, wet(raw_water)->100 %. */
static int map_raw_to_pct(uint16_t raw)
{
    if (s_raw_air == s_raw_water) {
        /* Degenerate calibration (denominator 0). Report fully-wet as the fail-safe:
         * the scheduler then will NOT start watering (DESIGN §2.6 "unsafe -> do not
         * run"). Recalibrate air/water points to fix. */
        ESP_LOGW(TAG, "raw_air==raw_water (%u) — uncalibrated; reporting 100%%", raw);
        return 100;
    }
    int32_t pct = ((int32_t)s_raw_air - (int32_t)raw) * 100
                / ((int32_t)s_raw_air - (int32_t)s_raw_water);
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    return (int)pct;
}

/* ---- public API ---- */

esp_err_t pp_moisture_init(void)
{
    if (s_adc) {                                   /* idempotent: just re-point */
        configure_channel_for_mode(pp_pump_get_mode());
        return ESP_OK;
    }

    adc_oneshot_unit_init_cfg_t ucfg = {
        .unit_id = pp_board()->adc_unit,              /* ADC_UNIT_1 only on ESP32-H2 */
    };
    esp_err_t err = adc_oneshot_new_unit(&ucfg, &s_adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(err));
        s_adc = NULL;
        return err;
    }

    configure_channel_for_mode(pp_pump_get_mode());
    ESP_LOGI(TAG, "init: ADC1 oneshot, %d samples/read", MOISTURE_SAMPLES);
    return ESP_OK;
}

void pp_moisture_on_mode_change(pump_mode_t new_mode)
{
    if (!s_adc) return;   /* not initialized yet — pp_moisture_init() will pick the mode */
    configure_channel_for_mode(new_mode);
}

void pp_moisture_set_enabled(bool en)
{
    s_enabled = en;
    /* If re-enabled after init, reclaim the channel for the current mode. */
    if (en && s_adc) configure_channel_for_mode(pp_pump_get_mode());
    ESP_LOGI(TAG, "%s", en ? "enabled" : "disabled");
}

bool pp_moisture_is_enabled(void)
{
    return s_enabled;
}

void pp_moisture_set_calibration(uint16_t raw_air, uint16_t raw_water)
{
    s_raw_air   = raw_air;
    s_raw_water = raw_water;
    ESP_LOGI(TAG, "calibration: air(dry)=%u water(wet)=%u", raw_air, raw_water);
}

int pp_moisture_read_percent(void)
{
    if (!s_enabled || !s_channel_ready) {
        s_ok = false;
        return -1;
    }

    int32_t sum = 0;
    for (int i = 0; i < MOISTURE_SAMPLES; i++) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_adc, s_channel, &raw);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "adc read failed: %s", esp_err_to_name(err));
            s_ok = false;
            return -1;
        }
        sum += raw;
    }
    uint16_t avg = (uint16_t)(sum / MOISTURE_SAMPLES);
    s_last_raw = avg;

    /* Out-of-range = shorted/open/disconnected sensor -> fault (fail-safe: caller must
     * treat as "unsafe -> do not run"). */
    if (avg < MOISTURE_FAULT_RAW_LO || avg > MOISTURE_FAULT_RAW_HI) {
        ESP_LOGW(TAG, "fault: raw=%u outside [%d..%d]", avg, MOISTURE_FAULT_RAW_LO, MOISTURE_FAULT_RAW_HI);
        s_ok = false;
        return -1;
    }

    int pct = map_raw_to_pct(avg);
    s_ok = true;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (s_cali_ok) {
        int mv = 0;
        if (adc_cali_raw_to_voltage(s_cali, avg, &mv) == ESP_OK) {
            ESP_LOGD(TAG, "raw=%u (%dmV) -> %d%%", avg, mv, pct);
        }
    } else
#endif
    {
        ESP_LOGD(TAG, "raw=%u -> %d%%", avg, pct);
    }
    return pct;
}

bool pp_moisture_ok(void)
{
    return s_ok;
}

uint16_t pp_moisture_last_raw(void)
{
    return s_last_raw;
}

#else  /* !CONFIG_PLANT_PUMP_ENABLE_MOISTURE — no-op stubs so app_main/scheduler still link */

esp_err_t pp_moisture_init(void)                                 { return ESP_OK; }
void      pp_moisture_on_mode_change(pump_mode_t m)              { (void)m; }
void      pp_moisture_set_enabled(bool en)                       { (void)en; }
bool      pp_moisture_is_enabled(void)                           { return false; }
void      pp_moisture_set_calibration(uint16_t air, uint16_t w)  { (void)air; (void)w; }
int       pp_moisture_read_percent(void)                         { return -1; }
bool      pp_moisture_ok(void)                                   { return false; }
uint16_t  pp_moisture_last_raw(void)                             { return 0; }

#endif /* CONFIG_PLANT_PUMP_ENABLE_MOISTURE */

/* ---- module descriptor (v2 registry): carries the calibration/enable glue that used to sit
 *      inline in plant_pump_init. No-ops on a build without the moisture ADC (stubs above). ---- */
#if CONFIG_PLANT_PUMP_ENABLE_MOISTURE
#include "pp_module.h"
#include "nvs_store.h"
static esp_err_t moisture_mod_init(void)
{
    if (pp_settings()->moisture_enabled) {
        pp_moisture_set_calibration(pp_settings()->moist_raw_air, pp_settings()->moist_raw_water);
        pp_moisture_set_enabled(true);
        esp_err_t e = pp_moisture_init();
        pp_moisture_on_mode_change(pp_settings()->mode);
        return e;
    }
    pp_moisture_set_enabled(false);
    return ESP_OK;
}
const pp_module_t pp_mod_moisture = { .name = "moisture", .init = moisture_mod_init };
#endif
