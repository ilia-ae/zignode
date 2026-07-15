/*
 * button.c — BOOT/user button on GPIO9 (active-LOW, external + internal pull-up).
 *
 * Gestures (thresholds from app_config.h):
 *   - short single press (<LONGPRESS, no second press) -> water for BUTTON_PUMP_PULSE_S
 *                                                          seconds (or cancel if running)
 *   - double press (two press-downs within DOUBLECLICK) -> toggle auto-water + report
 *   - long press (held >=LONGPRESS)                     -> Zigbee factory reset
 *
 * The ISR does nothing but drop an edge token on a queue; ALL debounce, timing and
 * gesture logic lives in a plain FreeRTOS task, so we never touch drivers or take a
 * mutex from interrupt context. The task is a small edge-driven state machine that
 * re-reads the pin level itself (after settling) rather than trusting the edge.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "button.h"
#include "board_pins.h"
#include "app_config.h"
#include "pump_control.h"
#include "scheduler.h"
#include "zigbee_device.h"
#include "status_led.h"
#include "nvs_store.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static const char *TAG = "button";

#define BTN_PRESSED_LEVEL 0                 /* active-LOW: 0 = pressed, 1 = released */
#define CONFIG_LED_HOLD_MS 600              /* keep magenta visible before the reboot */

static QueueHandle_t s_edge_q;              /* ISR -> task; carries only "an edge happened" */

/* ISR: keep it trivial. Just wake the task; it will read the level after debounce. */
static void IRAM_ATTR button_isr(void *arg)
{
    (void)arg;
    uint32_t tok = 0;
    BaseType_t hp_woken = pdFALSE;
    xQueueSendFromISR(s_edge_q, &tok, &hp_woken);   /* drop on full is fine — task re-reads level */
    if (hp_woken) portYIELD_FROM_ISR();
}

static inline bool is_pressed(void)
{
    return gpio_get_level(PIN_BUTTON) == BTN_PRESSED_LEVEL;
}

/* Block for the next edge, up to timeout_ms. Returns true on an edge, false on timeout. */
static bool wait_edge(uint32_t timeout_ms)
{
    uint32_t tok;
    return xQueueReceive(s_edge_q, &tok, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

/* Discard queued edges accumulated during a debounce settle (contact bounce), so the
 * next wait_edge() only fires on a genuinely new transition. */
static void drain_edges(void)
{
    uint32_t tok;
    while (xQueueReceive(s_edge_q, &tok, 0) == pdTRUE) { }
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void button_task(void *arg)
{
    (void)arg;
    for (;;) {
        /* 1. Idle: sleep until the ISR reports the first edge of a gesture. */
        uint32_t tok;
        xQueueReceive(s_edge_q, &tok, portMAX_DELAY);

        /* 2. Debounce and confirm a real press (else it was a release/bounce edge). */
        vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
        drain_edges();
        if (!is_pressed()) continue;

        const int64_t press_ms = now_ms();

        /* 3. Held: wait for release, but fire factory-reset the instant we cross the
         *    long-press threshold (no need to wait for the finger to lift). */
        bool long_press = false;
        for (;;) {
            int64_t held = now_ms() - press_ms;
            if (held >= BUTTON_LONGPRESS_MS) { long_press = true; break; }

            uint32_t budget = (uint32_t)(BUTTON_LONGPRESS_MS - held);   /* time left to long-press */
            if (wait_edge(budget)) {
                vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
                drain_edges();
                if (!is_pressed()) break;    /* genuine release -> short/double candidate */
                /* still down after a bounce: keep holding */
            }
            /* timeout with no edge: loop re-checks held and will trip long_press */
        }

        if (long_press) {
            ESP_LOGW(TAG, "long-press (%dms) -> factory reset", BUTTON_LONGPRESS_MS);
            status_led_set(LED_STATE_CONFIG);            /* magenta, made briefly visible */
            vTaskDelay(pdMS_TO_TICKS(CONFIG_LED_HOLD_MS));
            zigbee_factory_reset();                      /* leaves network, erases NVS, reboots */
            continue;                                    /* unreachable (device reboots) */
        }

        /* 4. First press released within the long-press window. Watch for a SECOND
         *    press-down to form a double-click; window is measured from the first
         *    press-down (spec: "two presses within DOUBLECLICK_MS"). */
        bool double_click = false;
        for (;;) {
            int64_t since = now_ms() - press_ms;
            if (since >= BUTTON_DOUBLECLICK_MS) break;    /* window closed -> single click */

            uint32_t budget = (uint32_t)(BUTTON_DOUBLECLICK_MS - since);
            if (!wait_edge(budget)) break;                /* no second edge -> single click */

            vTaskDelay(pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS));
            drain_edges();
            if (is_pressed()) { double_click = true; break; }   /* second press-down seen */
            /* release-echo/noise inside the window: keep watching */
        }

        status_led_blue_flash();   /* acknowledge the accepted gesture */

        if (double_click) {
            bool en = !scheduler_is_enabled();
            ESP_LOGI(TAG, "double-press -> auto-water %s", en ? "ON" : "OFF");
            scheduler_set_enabled(en);
            g_settings.auto_enabled = en;   /* persist so it survives reboot (matches the Zigbee path) */
            pump_settings_save_field();
            zigbee_report_auto(scheduler_is_enabled());
            /* the second press is still held; its release wakes the idle loop, where the
             * debounce guard sees "not pressed" and discards it — no spurious action. */
        } else if (pump_is_on()) {
            /* a run is in progress (button pulse / auto / Zigbee) -> let the button cancel it */
            ESP_LOGI(TAG, "short-press -> pump OFF (cancel)");
            pump_set(false);       /* fires the state cb -> LED cyan off + Zigbee report */
        } else {
            /* "water the plant now": a timed pulse that auto-stops after BUTTON_PUMP_PULSE_S.
             * pump_run_for() still enforces max-runtime / min-off / dry-run and drives the
             * RGB to LED_STATE_PUMPING (cyan) for the duration via the pump state callback. */
            ESP_LOGI(TAG, "short-press -> pump ON for %us", BUTTON_PUMP_PULSE_S);
            pump_run_for(BUTTON_PUMP_PULSE_S);
        }
    }
}

esp_err_t button_init(void)
{
    if (s_edge_q) return ESP_OK;   /* idempotent */

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BUTTON,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,      /* internal pull-up in addition to the board's */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_ANYEDGE,       /* need both press and release edges */
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    s_edge_q = xQueueCreate(8, sizeof(uint32_t));
    if (!s_edge_q) return ESP_ERR_NO_MEM;

    /* The ISR service may already be installed by another module — tolerate that. */
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_BUTTON, button_isr, NULL));

    if (xTaskCreate(button_task, "button", 4096, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "init: GPIO%d active-low (short=pump, double=auto, %ds hold=reset)",
             PIN_BUTTON, BUTTON_LONGPRESS_MS / 1000);
    return ESP_OK;
}
