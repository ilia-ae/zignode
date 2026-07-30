/*
 * button.c — BOOT/user button on GPIO9 (active-LOW, external + internal pull-up).
 *
 * Gestures (thresholds from app_config.h):
 *   - single short press                                -> TOGGLE pump ON/OFF (persistent)
 *   - double press (two press-downs within DOUBLECLICK) -> toggle auto-water + report
 *   - long press (held >=LONGPRESS)                     -> FULL factory reset: stops the pump,
 *     erases every persisted app setting (pump config, watering program, Wi-Fi credentials,
 *     antenna, display orientation), leaves the Zigbee network and reboots. The event log is
 *     kept — it is the record of why the device was reset.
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
#include "board.h"
#include "app_config.h"
#include "pump_control.h"
#include "watering_engine.h"
#include "zn_notify.h"
#include "status_led.h"
#include "nvs_store.h"
#include "zn_internal.h"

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
    return gpio_get_level(zn_board()->button) == BTN_PRESSED_LEVEL;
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
            zn_status_led_set(LED_STATE_CONFIG);            /* magenta, made briefly visible */
            vTaskDelay(pdMS_TO_TICKS(CONFIG_LED_HOLD_MS));
            zn_request_factory_reset();                      /* leaves network, erases NVS, reboots */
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

        zn_status_led_blue_flash();   /* acknowledge the accepted gesture */

        if (double_click) {
            bool en = !zn_we_is_enabled();
            ESP_LOGI(TAG, "double-press -> auto-water %s", en ? "ON" : "OFF");
            zn_we_set_enabled(en);
            zn_settings()->auto_enabled = en;   /* persist so it survives reboot (matches the Zigbee path) */
            zn_pump_settings_save_field();
            zn_notify_auto(zn_we_is_enabled());
            /* the second press is still held; its release wakes the idle loop, where the
             * debounce guard sees "not pressed" and discards it — no spurious action. */
        } else {
            /* single short press -> TOGGLE the pump on/off (persistent state, not a timed
             * pulse): each press flips the relay and it holds. zn_pump_set() fires the state
             * callback -> RGB cyan/idle + Zigbee report, so HA and the LED track it live.
             * The max-runtime safety cap still auto-stops a forgotten ON and the dry-run gate
             * inside zn_pump_set() still refuses; the min-off cooldown does not, by design — it
             * throttles the engine, not a finger. */
            bool on = !zn_pump_is_on();
            ESP_LOGI(TAG, "short-press -> pump %s", on ? "ON" : "OFF");
            zn_pump_set(on);
        }
    }
}

esp_err_t zn_button_init(void)
{
    if (s_edge_q) return ESP_OK;   /* idempotent */

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << zn_board()->button,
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
    ESP_ERROR_CHECK(gpio_isr_handler_add(zn_board()->button, button_isr, NULL));

    if (xTaskCreate(button_task, "button", 4096, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "init: GPIO%d active-low (tap=pump toggle, double=auto, %ds hold=reset)",
             zn_board()->button, BUTTON_LONGPRESS_MS / 1000);
    return ESP_OK;
}

/* ---- module descriptor (v2 registry) ---- */
#include "zn_module.h"
const zn_module_t zn_mod_button = { .name = "button", .init = zn_button_init };
