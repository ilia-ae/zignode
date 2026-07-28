/*
 * status_led.c — board status indicator, two backends selected by board_pins.h:
 *
 *   - M5NanoH2 (BOARD_HAS_WS2812): a single WS2812 pixel (data GPIO11, powered via
 *     GPIO10) renders the firmware state as a colour/animation, plus an on-board blue
 *     activity LED (GPIO4) blipped on each Zigbee command. Managed `led_strip` (RMT).
 *   - XIAO ESP32-C6 (BOARD_STATUS_LED_SIMPLE): one monochrome user LED (GPIO15,
 *     active-low). No colour, so each state maps to a distinct blink pattern; there is
 *     no separate activity LED, so the blue-flash calls are no-ops.
 *
 * A FreeRTOS task owns the LED; pp_status_led_set() just latches the state to show. A
 * single aligned enum store/load is atomic on these RISC-V cores -> plain volatile latch.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "status_led.h"
#include "board.h"
#include "pp_internal.h"
#include "pp_module.h"
#include "pump_control.h"       /* PUMP_FLAG_*, pp_pump_is_on() — for the event subscriber */
#include "watering_engine.h"    /* pp_we_is_enabled() */

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "led";

static volatile led_state_t s_state = LED_STATE_BOOT;

void pp_status_led_set(led_state_t s)
{
    s_state = s;   /* atomic latch; the animation task picks it up next tick */
}

#if defined(BOARD_STATUS_LED_SIMPLE)
/* ===================== single monochrome GPIO LED (XIAO C6) ===================== */

/* Polarity is a board fact, so it comes from the descriptor rather than a macro. */
#define LED_ON_LEVEL   (pp_board()->led_active_low ? 0 : 1)
#define LED_OFF_LEVEL  (pp_board()->led_active_low ? 1 : 0)

/* Per-state blink pattern (on_ms, off_ms). off_ms==0 => solid ON; on_ms==0 => solid OFF. */
static void pattern_for(led_state_t st, uint32_t *on_ms, uint32_t *off_ms)
{
    switch (st) {
    case LED_STATE_BOOT:        *on_ms = 150; *off_ms = 150;  break;  /* fast blink        */
    case LED_STATE_JOINING:     *on_ms = 200; *off_ms = 200;  break;  /* ~2.5 Hz           */
    case LED_STATE_JOINED_IDLE: *on_ms = 0;   *off_ms = 1;    break;  /* OFF (joined, idle)*/
    case LED_STATE_PUMPING:     *on_ms = 1;   *off_ms = 0;    break;  /* solid ON          */
    case LED_STATE_AUTO_WAIT:   *on_ms = 60;  *off_ms = 2440; break;  /* brief blip / 2.5s */
    case LED_STATE_DRYRUN:      *on_ms = 100; *off_ms = 400;  break;  /* slow blink        */
    case LED_STATE_ERROR:       *on_ms = 90;  *off_ms = 90;   break;  /* fast blink        */
    case LED_STATE_IDENTIFY:    *on_ms = 60;  *off_ms = 60;   break;  /* very fast         */
    case LED_STATE_CONFIG:      *on_ms = 150; *off_ms = 150;  break;  /* rapid blink       */
    default:                    *on_ms = 0;   *off_ms = 1;    break;  /* OFF               */
    }
}

static void anim_task(void *arg)
{
    (void)arg;
    for (;;) {
        led_state_t st = s_state;
        uint32_t on_ms, off_ms;
        pattern_for(st, &on_ms, &off_ms);
        if (off_ms == 0) {                              /* solid ON  */
            gpio_set_level(pp_board()->led_gpio, LED_ON_LEVEL);
            vTaskDelay(pdMS_TO_TICKS(60));
        } else if (on_ms == 0) {                        /* solid OFF */
            gpio_set_level(pp_board()->led_gpio, LED_OFF_LEVEL);
            vTaskDelay(pdMS_TO_TICKS(60));
        } else {                                        /* blink (re-check state each phase) */
            gpio_set_level(pp_board()->led_gpio, LED_ON_LEVEL);
            vTaskDelay(pdMS_TO_TICKS(on_ms));
            if (s_state != st) continue;
            gpio_set_level(pp_board()->led_gpio, LED_OFF_LEVEL);
            vTaskDelay(pdMS_TO_TICKS(off_ms));
        }
    }
}

esp_err_t pp_status_led_init(void)
{
    static bool s_inited;
    if (s_inited) return ESP_OK;   /* idempotent */

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pp_board()->led_gpio,
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    gpio_set_level(pp_board()->led_gpio, LED_OFF_LEVEL);

    if (xTaskCreate(anim_task, "led_anim", 2048, NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;

    s_inited = true;
    ESP_LOGI(TAG, "init: status LED on GPIO%d (active-%s)",
             pp_board()->led_gpio, pp_board()->led_active_low ? "low" : "high");
    return ESP_OK;
}

/* No separate activity LED on this board. */
void pp_status_led_blue(bool on)    { (void)on; }
void pp_status_led_blue_flash(void) { }

#else /* ===================== WS2812 pixel + blue LED (M5NanoH2) ===================== */

#include "led_strip.h"
#include "esp_timer.h"

/* WS2812 timing: 10 MHz RMT resolution is the community-standard tick for the
 * ~0.3/0.9 µs bit periods. A single pixel needs no DMA. */
#define RGB_RMT_RESOLUTION_HZ   (10 * 1000 * 1000)
#define ANIM_TICK_MS            30      /* render cadence — smooth breathing, cheap for 1 px */
#define BLUE_FLASH_MS           60      /* activity blip duration                            */

static led_strip_handle_t s_strip;
static esp_timer_handle_t s_blue_off_timer;   /* one-shot: ends a flash                      */

/* Steady base level the blue LED returns to after a flash (set by pp_status_led_blue). */
static volatile bool s_blue_hold = false;

/* ---- colour helpers ------------------------------------------------------- */

/* Write an (R,G,B) colour scaled to brightness `lvl` (0..255). Full component
 * values would be retina-searing on a WS2812 up close, so every state picks a
 * modest lvl below. led_strip handles the GRB byte order for us. */
static inline void px(uint8_t *r, uint8_t *g, uint8_t *b,
                      uint8_t R, uint8_t G, uint8_t B, uint8_t lvl)
{
    *r = (uint16_t)R * lvl / 255;
    *g = (uint16_t)G * lvl / 255;
    *b = (uint16_t)B * lvl / 255;
}

/* Triangle "breathing" brightness in [lo,hi] over `period` ms. */
static uint8_t breathe(uint32_t t_ms, uint32_t period, uint8_t lo, uint8_t hi)
{
    uint32_t p    = t_ms % period;
    uint32_t half = period / 2;
    uint32_t tri  = (p < half) ? p : (period - p);          /* 0..half..0 */
    return (uint8_t)(lo + (uint32_t)(hi - lo) * tri / half);
}

/* 50 % duty blink: true for the first half of each `period` ms. */
static inline bool blink_on(uint32_t t_ms, uint32_t period)
{
    return (t_ms % period) < period / 2;
}

/* Map the current state to a pixel colour for time `t_ms`. Colours per DESIGN §5. */
static void render(led_state_t st, uint32_t t_ms, uint8_t *r, uint8_t *g, uint8_t *b)
{
    switch (st) {
    case LED_STATE_BOOT:                                       /* white pulse */
        px(r, g, b, 255, 255, 255, breathe(t_ms, 2000, 6, 90));
        break;
    case LED_STATE_JOINING:                                    /* blue blink */
        px(r, g, b, 0, 0, 255, blink_on(t_ms, 700) ? 130 : 0);
        break;
    case LED_STATE_JOINED_IDLE:                                /* dim green */
        px(r, g, b, 0, 255, 0, 22);
        break;
    case LED_STATE_PUMPING:                                    /* solid cyan */
        px(r, g, b, 0, 255, 255, 110);
        break;
    case LED_STATE_AUTO_WAIT:                                  /* dim teal */
        px(r, g, b, 0, 200, 140, 30);
        break;
    case LED_STATE_DRYRUN:                                     /* amber (blocked) */
        px(r, g, b, 255, 120, 0, 120);
        break;
    case LED_STATE_ERROR:                                      /* red blink */
        px(r, g, b, 255, 0, 0, blink_on(t_ms, 500) ? 170 : 0);
        break;
    case LED_STATE_IDENTIFY:                                   /* fast white blink */
        px(r, g, b, 255, 255, 255, blink_on(t_ms, 160) ? 200 : 0);
        break;
    case LED_STATE_CONFIG:                                     /* magenta pulse */
        px(r, g, b, 255, 0, 255, breathe(t_ms, 1200, 30, 130));
        break;
    default:
        px(r, g, b, 0, 0, 0, 0);
        break;
    }
}

/* ---- animation task ------------------------------------------------------- */

static void anim_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t t_ms = (uint32_t)(esp_timer_get_time() / 1000);
        uint8_t r, g, b;
        render(s_state, t_ms, &r, &g, &b);
        led_strip_set_pixel(s_strip, 0, r, g, b);
        led_strip_refresh(s_strip);
        vTaskDelay(pdMS_TO_TICKS(ANIM_TICK_MS));
    }
}

/* ---- blue activity LED ---------------------------------------------------- */

/* One-shot timer body: a flash is over, fall back to whatever steady level is held. */
static void blue_off_cb(void *arg)
{
    (void)arg;
    gpio_set_level(pp_board()->led_secondary, s_blue_hold ? 1 : 0);
}

/* ---- public API ----------------------------------------------------------- */

esp_err_t pp_status_led_init(void)
{
    if (s_strip) return ESP_OK;   /* idempotent */

    /* Blue LED (GPIO4) + WS2812 power-enable (GPIO10) as plain outputs. Power the
     * pixel BEFORE creating the RMT device so its first refresh actually lands. */
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << pp_board()->led_secondary) | (1ULL << pp_board()->led_power),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;

    gpio_set_level(pp_board()->led_secondary, 0);      /* blue off  */
    gpio_set_level(pp_board()->led_power, 1);     /* WS2812 rail ON */
    vTaskDelay(pdMS_TO_TICKS(10));        /* let the load switch + LED supply settle */

    /* Create the RMT-backed strip on the data pin. Single WS2812, GRB. */
    led_strip_config_t strip_cfg = {
        .strip_gpio_num        = pp_board()->led_gpio,
        .max_leds              = 1,
        .led_pixel_format      = LED_PIXEL_FORMAT_GRB,   /* led_strip 2.5.x API */
        .led_model             = LED_MODEL_WS2812,
        .flags                 = { .invert_out = false },
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = RGB_RMT_RESOLUTION_HZ,
        .mem_block_symbols = 48,   /* ESP32-H2 RMT = 48 words/channel; 64 would grab a 2nd
                                      block (2 of only 2 TX channels), starving the IR TX.
                                      A single WS2812 pixel needs 24 symbols — 48 is ample. */
        .flags             = { .with_dma = false },
    };
    err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "led_strip_new_rmt_device failed: %s", esp_err_to_name(err));
        return err;
    }
    led_strip_clear(s_strip);   /* start dark */

    /* One-shot timer that ends a blue activity flash. */
    const esp_timer_create_args_t targs = {
        .callback = blue_off_cb, .name = "led_blue_off", .dispatch_method = ESP_TIMER_TASK,
    };
    err = esp_timer_create(&targs, &s_blue_off_timer);
    if (err != ESP_OK) return err;

    if (xTaskCreate(anim_task, "led_anim", 2560, NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "init: WS2812 on GPIO%d (powered via GPIO%d), blue LED GPIO%d",
             pp_board()->led_gpio, pp_board()->led_power, pp_board()->led_secondary);
    return ESP_OK;
}

void pp_status_led_blue(bool on)
{
    s_blue_hold = on;
    gpio_set_level(pp_board()->led_secondary, on ? 1 : 0);
}

void pp_status_led_blue_flash(void)
{
    /* Non-blocking: drive HIGH now, re-arm the one-shot to restore the held level.
     * esp_timer_start_once fails if already armed, so stop first (coalesces rapid
     * flashes into one that ends BLUE_FLASH_MS after the last call). */
    gpio_set_level(pp_board()->led_secondary, 1);
    esp_timer_stop(s_blue_off_timer);
    esp_timer_start_once(s_blue_off_timer, (uint64_t)BLUE_FLASH_MS * 1000ULL);
}

#endif /* BOARD_STATUS_LED_SIMPLE */

/* ---- module descriptor + event subscriber (common to both LED backends) ----
 * Absorbs the LED logic that used to live in plant_pump.c's on_pump_state / on_sched_state and
 * the LED half of pp_notify_auto: a live run (PUMPING) always wins, a dry-run/sensor-fault shows
 * the fault colour, and otherwise the LED tracks whether automation is armed. */
static esp_err_t led_init(void)
{
    esp_err_t e = pp_status_led_init();
    pp_status_led_set(LED_STATE_BOOT);
    return e;
}

static void led_on_event(const pp_event_t *ev)
{
    switch (ev->type) {
    case PP_EV_PUMP:
        if (ev->pump.flags & (PUMP_FLAG_DRYRUN_BLOCK | PUMP_FLAG_SENSOR_FAULT))
            pp_status_led_set(LED_STATE_DRYRUN);
        else if (ev->pump.on)
            pp_status_led_set(LED_STATE_PUMPING);
        else
            pp_status_led_set(pp_we_is_enabled() ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
        break;
    case PP_EV_SCHED:
        if (!pp_pump_is_on())
            pp_status_led_set(ev->sched.watering ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
        break;
    case PP_EV_AUTO:
        /* Never overrides a live run: PUMPING wins while the pump is on. */
        if (!pp_pump_is_on())
            pp_status_led_set(ev->automation.enabled ? LED_STATE_AUTO_WAIT : LED_STATE_JOINED_IDLE);
        break;
    default: break;
    }
}

const pp_module_t pp_mod_status_led = {
    .name = "status_led", .init = led_init, .on_event = led_on_event,
};
