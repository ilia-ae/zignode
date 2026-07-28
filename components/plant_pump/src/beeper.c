/*
 * beeper.c — passive buzzer (Seeed XIAO Expansion Base, LEDC PWM). Short, NON-BLOCKING audible
 * cues driven by broadcast events: a bright chirp when the pump starts, a lower one when it
 * stops, a long low tone on a dry-run/sensor fault. A one-shot timer turns the tone off, so
 * on_event never blocks the caller (which may be the pump callback or an esp_timer task).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "pp_module.h"
#include "pp_internal.h"
#include "board_pins.h"        /* BOARD_HAS_BUZZER must be visible BEFORE the gate below */

#if CONFIG_PLANT_PUMP_ENABLE_BEEPER && defined(BOARD_HAS_BUZZER)

#include "board.h"
#include "pump_control.h"       /* PUMP_FLAG_* */
#include "driver/ledc.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "beeper";

#define BEEP_MODE    LEDC_LOW_SPEED_MODE
#define BEEP_TIMER   LEDC_TIMER_0
#define BEEP_CHANNEL LEDC_CHANNEL_0
#define BEEP_RES     LEDC_TIMER_10_BIT   /* 0..1023 duty */

static esp_timer_handle_t s_off;         /* one-shot: silence the tone */

static void silence(void *arg)
{
    (void)arg;
    ledc_set_duty(BEEP_MODE, BEEP_CHANNEL, 0);
    ledc_update_duty(BEEP_MODE, BEEP_CHANNEL);
}

static void tone(uint32_t freq_hz, uint32_t ms)
{
    if (!freq_hz) { silence(NULL); return; }
    ledc_set_freq(BEEP_MODE, BEEP_TIMER, freq_hz);
    ledc_set_duty(BEEP_MODE, BEEP_CHANNEL, 512);      /* ~50% square wave */
    ledc_update_duty(BEEP_MODE, BEEP_CHANNEL);
    esp_timer_stop(s_off);                            /* coalesce back-to-back tones */
    esp_timer_start_once(s_off, (uint64_t)ms * 1000ULL);
}

static void beep_on_event(const pp_event_t *ev)
{
    if (ev->type != PP_EV_PUMP) return;
    if (ev->pump.flags & (PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_SENSOR_FAULT)) tone(400, 300);
    else if (ev->pump.on)                                                    tone(2000, 90);
    else                                                                     tone(1500, 90);
}

static esp_err_t beeper_init(void)
{
    const pp_board_t *b = pp_board();

    ledc_timer_config_t t = {
        .speed_mode      = BEEP_MODE,
        .timer_num       = BEEP_TIMER,
        .duty_resolution = BEEP_RES,
        .freq_hz         = 2000,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    esp_err_t e = ledc_timer_config(&t);
    if (e != ESP_OK) { ESP_LOGW(TAG, "ledc timer: %s", esp_err_to_name(e)); return e; }

    ledc_channel_config_t c = {
        .gpio_num   = b->buzzer,
        .speed_mode = BEEP_MODE,
        .channel    = BEEP_CHANNEL,
        .timer_sel  = BEEP_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    e = ledc_channel_config(&c);
    if (e != ESP_OK) { ESP_LOGW(TAG, "ledc channel: %s", esp_err_to_name(e)); return e; }

    const esp_timer_create_args_t a = { .callback = silence, .name = "beep_off" };
    esp_timer_create(&a, &s_off);

    tone(2200, 60);                                   /* a short "I'm alive" chirp at boot */
    ESP_LOGI(TAG, "buzzer on GPIO%d", (int)b->buzzer);
    return ESP_OK;
}

const pp_module_t pp_mod_beeper = { .name = "beeper", .init = beeper_init, .on_event = beep_on_event };

#endif /* CONFIG_PLANT_PUMP_ENABLE_BEEPER && BOARD_HAS_BUZZER */
