/*
 * envpro.c — M5Stack Unit ENV Pro (U169): a BME688 on the shared I2C bus at 0x77.
 *
 * Temperature, humidity, pressure and gas resistance. The measurement maths is NOT reimplemented
 * here: src/vendor/bme68x is Bosch's own BSD-3-Clause sensor API, used verbatim. Compensating a
 * BME688 by hand is ~400 lines of calibration arithmetic where a single transposed coefficient
 * yields a reading that looks perfectly plausible and is simply wrong.
 *
 * What this file adds is the wiring: the I2C callbacks, a forced-mode measurement cycle that never
 * blocks the timer task, and getters for the display, the panel and Zigbee.
 *
 * IAQ / eCO2 / bVOC are not sensor readings — no BME688 register holds them. The hardware measures
 * gas RESISTANCE in ohms; the indices are computed from it, here by src/iaq.c (open, MIT) rather
 * than by Bosch's BSEC (closed blob, clickthrough licence, cannot ship in this repo). Both raw
 * resistance and the derived indices are reported, and the indices carry an accuracy flag.
 * See iaq.h for the algorithm and docs/BOARDS.md for the optional BSEC route.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_internal.h"
#include "board_pins.h"        /* BOARD_HAS_I2C must be visible BEFORE the gate below */

#if CONFIG_ZIGNODE_ENABLE_ENVPRO && defined(BOARD_HAS_I2C)

#include "i2c_bus.h"
#include "envpro.h"
#include "iaq.h"
#include "vendor/bme68x/bme68x.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include <string.h>

static const char *TAG = "envpro";

#define ENVPRO_ADDR   0x77          /* U169 straps ADDR high; 0x76 is the alternative */

static i2c_master_dev_handle_t s_dev;
static struct bme68x_dev       s_bme;
static struct bme68x_conf      s_conf;
static struct bme68x_heatr_conf s_heat;
static esp_timer_handle_t      s_cycle;      /* periodic: kicks a measurement            */
static esp_timer_handle_t      s_collect;    /* one-shot: reads it once the sensor is done */
static esp_timer_handle_t      s_retry;      /* one-shot: re-tries while the heater is cold */
static uint8_t                 s_retries;

static zn_env_t s_last;                      /* published reading; .valid until proven otherwise */

/* ---- Bosch API glue: it owns the protocol, we only move bytes ---- */

static BME68X_INTF_RET_TYPE i2c_rd(uint8_t reg, uint8_t *buf, uint32_t len, void *ctx)
{
    (void)ctx;
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 200) == ESP_OK ? 0 : -1;
}

static BME68X_INTF_RET_TYPE i2c_wr(uint8_t reg, const uint8_t *buf, uint32_t len, void *ctx)
{
    (void)ctx;
    /* The API hands over register + payload separately; the wire wants one transaction. */
    uint8_t tx[32];
    if (len + 1 > sizeof(tx)) return -1;
    tx[0] = reg;
    memcpy(tx + 1, buf, len);
    return i2c_master_transmit(s_dev, tx, len + 1, 200) == ESP_OK ? 0 : -1;
}

static void delay_us(uint32_t us, void *ctx) { (void)ctx; esp_rom_delay_us(us); }

/* ---- measurement ----------------------------------------------------------------------------
 * Forced mode: the sensor sleeps, is told to take exactly one reading, and sleeps again — the
 * right shape for a device that samples every half minute rather than continuously, and it keeps
 * the gas heater off in between.
 *
 * A conversion with the heater takes a few hundred milliseconds. That wait is NOT spent blocking
 * the esp_timer task (which also drives the display refresh and the scroll wheel); the cycle timer
 * only starts the measurement and arms a one-shot to collect it. */

static void collect(void *arg)
{
    (void)arg;
    struct bme68x_data d;
    uint8_t n = 0;
    if (bme68x_get_data(BME68X_FORCED_MODE, &d, &n, &s_bme) != BME68X_OK || n == 0) {
        s_last.valid = false;
        return;
    }
    s_last.temp_c100  = d.temperature;             /* already x100 in the integer build */
    s_last.rh_m1000   = d.humidity;                /* x1000 */
    s_last.press_pa   = d.pressure;
    s_last.gas_ohm    = d.gas_resistance;
    /* The gas figure is only meaningful once the heater has stabilised; the sensor says so
     * itself rather than us guessing from elapsed time. */
    s_last.gas_valid  = (d.status & BME68X_GASM_VALID_MSK) && (d.status & BME68X_HEAT_STAB_MSK);
    s_last.valid      = true;
    s_last.age_s      = 0;

    /* The nominal interval and NOT the measured delta since the last call: iaq.c spends dt_s on a
     * burn-in clock that is meant to count seconds the film actually spent being measured. A bus
     * outage or a lost cycle is time nothing was sampled, and handing it over would buy "trust
     * high" for a burn-in that never ran — the one number on that page a user is asked to believe. */
    zn_iaq_update(s_last.gas_ohm, s_last.rh_m1000, s_last.gas_valid,
                  CONFIG_ZIGNODE_ENVPRO_INTERVAL_S);

    /* From cold the heater needs a few forced cycles to reach 320 C, so the FIRST measurement after
     * every boot comes back flagged unstable — which is normal, not a fault. Waiting a whole
     * interval to try again left the air-quality page with nothing to show for the first half
     * minute of every boot. Retry quickly until it settles instead, bounded so a genuinely dead
     * heater cannot spin the timer forever. */
    if (!s_last.gas_valid) {
        if (s_retries < 15) {
            s_retries++;
            esp_timer_stop(s_retry);
            esp_timer_start_once(s_retry, 2000000ULL);       /* 2 s */
        } else if (s_retries == 15) {
            s_retries++;                                     /* log once, then stop complaining */
            ESP_LOGW(TAG, "gas heater never reported stable — reporting T/RH/P only");
        }
    } else {
        /* A retry armed by the previous sample is moot now the heater has settled, and one still
         * pending will fire anyway: at short intervals it lands after this collect and buys a
         * second 320 C burn plus a second dt_s on a clock that only advanced once in wall time. */
        esp_timer_stop(s_retry);
        s_retries = 0;
    }

    ESP_LOGD(TAG, "%d.%02d C  %lu.%03lu %%  %lu Pa  gas %lu ohm%s",
             s_last.temp_c100 / 100, abs(s_last.temp_c100) % 100,
             (unsigned long)(s_last.rh_m1000 / 1000), (unsigned long)(s_last.rh_m1000 % 1000),
             (unsigned long)s_last.press_pa, (unsigned long)s_last.gas_ohm,
             s_last.gas_valid ? "" : " (heater not stable)");
}

static void cycle(void *arg)
{
    (void)arg;
    if (!s_dev) return;
    if (s_last.valid && s_last.age_s < 0xFFFF) s_last.age_s += CONFIG_ZIGNODE_ENVPRO_INTERVAL_S;

    if (bme68x_set_op_mode(BME68X_FORCED_MODE, &s_bme) != BME68X_OK) return;

    /* Ask the API how long this configuration actually needs, rather than hard-coding a delay
     * that silently breaks the moment the oversampling or heater profile changes. */
    uint32_t us = bme68x_get_meas_dur(BME68X_FORCED_MODE, &s_conf, &s_bme)
                + (uint32_t)s_heat.heatr_dur * 1000u;
    esp_timer_stop(s_collect);
    esp_timer_start_once(s_collect, us + 20000);   /* + margin */
}

/* ---- public ---- */

bool zn_env_read(zn_env_t *out)
{
    if (!s_dev || !s_last.valid) return false;
    if (out) *out = s_last;
    return true;
}

bool zn_env_present(void) { return s_dev != NULL; }

static esp_err_t envpro_init(void)
{
    i2c_master_bus_handle_t bus = zn_i2c_bus();
    if (!bus) return ESP_ERR_INVALID_STATE;

    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = ENVPRO_ADDR,
        .scl_speed_hz    = 400000,
    };
    if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) { s_dev = NULL; return ESP_FAIL; }

    s_bme.intf     = BME68X_I2C_INTF;
    s_bme.read     = i2c_rd;
    s_bme.write    = i2c_wr;
    s_bme.delay_us = delay_us;
    s_bme.intf_ptr = NULL;
    s_bme.amb_temp = 25;

    if (bme68x_init(&s_bme) != BME68X_OK) {
        ESP_LOGW(TAG, "no BME688 at 0x%02x — skipping", ENVPRO_ADDR);
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    /* Oversampling per Bosch's own recommendation for a weather/air-quality use case, filter off:
     * we sample every N seconds, so the IIR filter would only add lag with nothing to smooth. */
    s_conf.filter  = BME68X_FILTER_OFF;
    s_conf.odr     = BME68X_ODR_NONE;
    s_conf.os_hum  = BME68X_OS_2X;
    s_conf.os_pres = BME68X_OS_4X;
    s_conf.os_temp = BME68X_OS_8X;
    if (bme68x_set_conf(&s_conf, &s_bme) != BME68X_OK) return ESP_FAIL;

    /* 320 C for 150 ms is Bosch's reference gas profile — the point the readings are comparable
     * against, so it is not a number to improvise. */
    s_heat.enable     = BME68X_ENABLE;
    s_heat.heatr_temp = 320;
    s_heat.heatr_dur  = 150;
    if (bme68x_set_heatr_conf(BME68X_FORCED_MODE, &s_heat, &s_bme) != BME68X_OK) return ESP_FAIL;

    zn_iaq_load();   /* before the first cycle, so a reboot does not restart the burn-in */

    const esp_timer_create_args_t ca = { .callback = collect, .name = "env_rd" };
    esp_timer_create(&ca, &s_collect);
    const esp_timer_create_args_t ra = { .callback = cycle, .name = "env_rt" };
    esp_timer_create(&ra, &s_retry);
    const esp_timer_create_args_t pa = { .callback = cycle, .name = "env" };
    esp_timer_create(&pa, &s_cycle);
    esp_timer_start_periodic(s_cycle, (uint64_t)CONFIG_ZIGNODE_ENVPRO_INTERVAL_S * 1000000ULL);
    cycle(NULL);                                   /* do not make the first reading wait a cycle */

    ESP_LOGI(TAG, "BME688 up @0x%02x (chip 0x%02x), every %ds", ENVPRO_ADDR, s_bme.chip_id,
             CONFIG_ZIGNODE_ENVPRO_INTERVAL_S);
    return ESP_OK;
}

const zn_module_t zn_mod_envpro = { .name = "envpro", .init = envpro_init };

#else  /* not built — callers stay unconditional */

#include "envpro.h"
bool zn_env_present(void)        { return false; }
bool zn_env_read(zn_env_t *out)  { (void)out; return false; }

#endif /* CONFIG_ZIGNODE_ENABLE_ENVPRO && BOARD_HAS_I2C */
