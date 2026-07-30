/*
 * scroll.c — M5Stack Unit Scroll (U186) as the display's input device.
 *
 * A hollow-shaft EC10E encoder, a push button and a WS2812C, all behind an STM32F030 that speaks
 * I2C at 0x40 — so it drops onto the same bus the OLED and the RTC already share (SDA/SCL, 3V3,
 * GND) with no pins of its own.
 *
 * Turning the wheel pages the display; the button carries three gestures — short does whatever the
 * visible page offers (oled.h's page-action contract), double goes home, long turns the picture
 * over. That is the whole point of the unit here: with a wheel present, a screen that advances on
 * a timer is a nuisance, so auto-paging defaults OFF (ZIGNODE_OLED_AUTO_PAGE) and this drives the
 * pages instead.
 *
 * Register map and semantics are from M5's own library (m5stack/M5Unit-Scroll), not guessed:
 *   0x10  encoder, int16, absolute      0x20  button, 1 byte, 0x00 = PRESSED (active-LOW)
 *   0x30  RGB, 4 bytes [index,R,G,B]    0x50  encoder INCREMENT since the last read, int16
 *   0xFE  firmware version
 * The increment register is what this uses: it needs no absolute value and cannot wrap.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_internal.h"
#include "board_pins.h"        /* BOARD_HAS_I2C must be visible BEFORE the gate below */

#if CONFIG_ZIGNODE_ENABLE_SCROLL && defined(BOARD_HAS_I2C)

#include "i2c_bus.h"
#include "oled.h"
#include "pump_control.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "scroll";

#define SCROLL_ADDR        0x40
#define REG_ENCODER        0x10
#define REG_BUTTON         0x20
#define REG_RGB            0x30
#define REG_INC_ENCODER    0x50
#define REG_FW_VERSION     0xFE

#define POLL_MS            60      /* a wheel needs to feel immediate; 60 ms is well under that */

/* Which way the unit calls "positive" depends on how the wheel is physically mounted, so it is a
 * setting rather than an assumption; inverted means turning DOWN moves right (next page).
 * Resolved with #if and not a ternary because a Kconfig bool left at n is not defined at ALL, so
 * `CONFIG_..._INVERT ? -1 : +1` compiles here only for as long as nobody clears the option. */
#if CONFIG_ZIGNODE_SCROLL_INVERT
#define WHEEL_DIR          (-1)
#else
#define WHEEL_DIR          (+1)
#endif

/* Gesture thresholds live in milliseconds and become whole polls through TICKS(), rounded UP: a
 * threshold that trips one sample early is a gesture the user did not make. */
#define TICKS(ms)          (((ms) + POLL_MS - 1) / POLL_MS)

#define SCROLL_LONGPRESS_MS 800    /* hold to flip the display — long enough not to fire by accident */
#define SCROLL_DOUBLE_MS    350    /* how long after a release a new press still counts as the
                                    * second half of a pair. Nothing WAITS on this window (see the
                                    * gesture block in tick()), so it can afford to be wide: the
                                    * only cost of a wide window is two deliberate separate
                                    * presses read as one double, and nobody taps a wheel button
                                    * twice on purpose inside a third of a second. Too narrow
                                    * costs more — at a 60 ms sample the second press has to stay
                                    * down through a poll to be seen at all. */
#define SCROLL_FLASH_MS     240    /* how long the LED holds an acknowledgement colour. Under
                                    * ~150 ms a flash is missable if you happen to blink; much
                                    * longer and it is still lit when you glance back at the wheel,
                                    * where it reads as a state the unit is in rather than a reply
                                    * to what you just did. */

static i2c_master_dev_handle_t s_dev;
static esp_timer_handle_t      s_tick;
static int32_t                 s_accum;        /* encoder counts not yet spent on a page turn */
static int                     s_led_rgb = -1; /* last colour written; -1 forces the first write */
static uint8_t                 s_flash_ticks;  /* polls the acknowledgement colour still holds */

/* Button gesture state. The unit exposes a LEVEL in a register, not an interrupt, so every gesture
 * here is a shape in the sequence of polled levels. */
static bool                    s_btn_prev;     /* level last poll; every gesture is an edge */
static int                     s_held_ticks;   /* polls held down; 0 whenever it is up */
static bool                    s_resolved;     /* this press already produced its gesture */
static uint8_t                 s_pair_ticks;   /* polls left for a second press to pair */

static esp_err_t rd(uint8_t reg, void *buf, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100);
}

static void led(uint8_t r, uint8_t g, uint8_t b)
{
    /* Repeats are dropped here rather than at each call site, because every caller below runs at
     * the 60 ms poll and none of them knows what the others last asked for. This is an I2C write
     * on the bus the display flushes 1 KB frames over: a light that re-states the same colour
     * sixteen times a second is stealing bus time from the picture to say nothing. */
    const int want = (r << 16) | (g << 8) | b;
    if (want == s_led_rgb) return;

    /* [index, R, G, B] — the index comes FIRST, which is easy to get backwards when the library
     * API takes a packed 0xRRGGBB. */
    uint8_t tx[5] = { REG_RGB, 0x00, r, g, b };

    /* Cache what the LED IS, not what it was asked for: recording an unsent colour would make the
     * check above suppress every retry, and the resting light only ever alternates between two
     * colours — one NACKed write would leave it lying until the next transition. A unit that has
     * stopped answering then retries at the poll rate, which costs no more than the two reads
     * tick() already spends on it. */
    if (i2c_master_transmit(s_dev, tx, sizeof(tx), 100) == ESP_OK) s_led_rgb = want;
}

/* Acknowledge a gesture on the LED, then let the resting colour come back on its own.
 *
 * The display already says WHAT happened, so this only has to say that the press was seen — but it
 * is also the ONLY answer left when the display is absent or has stopped answering, which is
 * exactly when zn_oled_action() returns false without a word and a user starts pressing harder. */
static void flash(bool acted)
{
    if (acted) led(40, 40, 40);                /* white: the press landed and something happened */
    else       led(60, 16, 0);                 /* amber, not red: "nothing here" is not a fault */
    s_flash_ticks = TICKS(SCROLL_FLASH_MS);
}

static void tick(void *arg)
{
    (void)arg;
    if (!s_dev) return;

    /* ---- wheel ---- */
    int16_t inc = 0;
    if (rd(REG_INC_ENCODER, &inc, sizeof(inc)) == ESP_OK && inc != 0) {
        ESP_LOGD(TAG, "inc %+d", (int)inc);

        const int dir = WHEEL_DIR;

        if (CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP <= 0) {
            /* One page per DETENT, without needing to know how many counts a detent is worth:
             * at a 60 ms poll a single click lands inside one sample, so "there was movement
             * this sample" is exactly one step. Spinning fast then pages at most once per poll,
             * which reads as smooth rather than flying past everything. */
            zn_oled_page_step(inc > 0 ? dir : -dir);
            s_accum = 0;
        } else {
            const int32_t per = CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP;
            s_accum += inc;
            /* At most one page per poll, surplus counts dropped — the same ceiling the branch
             * above gets for free, made explicit here because this branch is driven by a NUMBER
             * rather than by "there was movement". Spending the whole accumulator instead would
             * turn one flipped high byte in an unchecksummed int16 into 0x7FFF/per page turns,
             * each of them a ~25 ms full repaint inside the esp_timer task the display, the ENV
             * cycle and this poll all share. Honest counts arrive at the same place more slowly:
             * a spun wheel asks for more pages a second than the glass can draw, and the arrears
             * would still be paging after the hand stopped. */
            if      (s_accum >=  per) { s_accum = 0; zn_oled_page_step(dir);  }
            else if (s_accum <= -per) { s_accum = 0; zn_oled_page_step(-dir); }
        }
    }

    /* ---- button: three gestures on one switch ---------------------------------------------
     *
     * The interesting one is the double press, because the obvious way to detect it is to hold the
     * first press back until the pairing window expires and see whether a second arrives — which
     * taxes EVERY single press with that delay in order to catch the rare double. On a control
     * whose whole job is to feel immediate, that is the wrong trade.
     *
     * So the first press is not held back at all. It fires on its own release edge, and a second
     * press arriving inside the window ADDS the global meaning on top. A double press therefore
     * means "do the page's thing, then go home" — one sentence, learned in one try — and a single
     * press is exactly as prompt as it was when it was the only gesture.
     *
     * What that trade costs is one case: a double press on the Pump page leaves the 10 s dose
     * running that the first half started, from someone who meant only to navigate. It is worth
     * paying, because the gesture lands you on the page showing that dose, with a moving bar and a
     * stop under the next press — visible, and one click from undone. Making every press feel slow
     * would be the more expensive fix. ---- */
    uint8_t b = 1;
    if (rd(REG_BUTTON, &b, 1) == ESP_OK) {
        const bool pressed = (b == 0x00);          /* active-LOW, per M5's getButtonStatus() */

        if (s_pair_ticks) s_pair_ticks--;

        if (pressed && !s_btn_prev && s_pair_ticks) {
            /* Resolved on the DOWN edge: the pair is complete the moment the second press starts,
             * and waiting for its release would only add however long a finger happens to rest
             * there. The consequence to know about is that a press beginning inside the window is
             * a double whatever it does next — so the flip wants a moment's pause after a click. */
            s_pair_ticks = 0;
            s_resolved   = true;            /* ...so its release is not ALSO a short press */
            zn_oled_page_home();
            flash(zn_oled_present());
            ESP_LOGI(TAG, "double press -> home");
        } else if (pressed) {
            s_held_ticks++;
            /* Long press fires the moment the threshold is crossed, not on release: the flip is
             * visible immediately, so the wheel tells you when to let go. */
            if (!s_resolved && s_held_ticks >= TICKS(SCROLL_LONGPRESS_MS)) {
                s_resolved = true;
                flash(zn_oled_set_flip(!zn_oled_flipped()) == ESP_OK);
                ESP_LOGI(TAG, "long press -> display %s", zn_oled_flipped() ? "flipped" : "upright");
            }
        } else {
            if (s_btn_prev && !s_resolved) {
                /* Short press acts on RELEASE, so a press that turns out to be long does not also
                 * fire the page's action on the way through. */
                const bool acted = zn_oled_action();
                /* False means the page had nothing to give this press, so it falls through to the
                 * global meaning rather than being swallowed — that is the whole reason the call
                 * returns a bool. Taking the toast with it is safe: compose() redraws a live toast
                 * onto whatever page it lands on, so the refusal is still readable afterwards. And
                 * the one refusal that actually moves you, Wi-Fi's "not while pumping", moves you
                 * to the pump page that IS the reason. */
                if (!acted) zn_oled_page_home();
                flash(acted);
                s_pair_ticks = TICKS(SCROLL_DOUBLE_MS);
                ESP_LOGI(TAG, "short press -> %s", acted ? "page action" : "home");
            }
            s_held_ticks = 0;
            s_resolved   = false;
        }
        s_btn_prev = pressed;
    }

    /* ---- LED: the pump at rest, a gesture acknowledgement on top of it. The unit is a status
     * light when nobody is looking at the screen and an answer when somebody just pressed it, and
     * the flash expiring here is what hands the light back to the pump. led() drops any write that
     * would not change the colour, so at rest this whole block costs nothing on the bus. ---- */
    if (s_flash_ticks)        s_flash_ticks--;
    else if (zn_pump_is_on()) led(0, 60, 0);       /* green, dim — it sits at eye level */
    else                      led(0, 0, 8);        /* barely-there blue = powered, idle */
}

/* Attach to whichever bus the unit actually answers on, second port first. It is a Grove-style
 * plug: which header it ends up in is a wiring decision that changes while a rig is being built,
 * and making the config chase the cable is a step that adds nothing — the unit either answers or
 * it does not. Probing costs one register read per bus at boot. */
static esp_err_t attach(i2c_master_bus_handle_t bus, const char *which, uint8_t *fw_out)
{
    if (!bus) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = SCROLL_ADDR,
        .scl_speed_hz    = 400000,
    };
    if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) { s_dev = NULL; return ESP_FAIL; }

    /* Adding a device does not touch the wire, so read something back: without this a missing
     * unit is only discovered later, as silent no-ops. */
    if (rd(REG_FW_VERSION, fw_out, 1) != ESP_OK) {
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "found on the %s", which);
    return ESP_OK;
}

static esp_err_t scroll_init(void)
{
    uint8_t fw = 0;
    if (attach(zn_i2c_bus2(), "second port (D6/D7)", &fw) != ESP_OK &&
        attach(zn_i2c_bus(),  "shared bus", &fw) != ESP_OK) {
        ESP_LOGW(TAG, "no Unit Scroll at 0x%02x on either bus — skipping", SCROLL_ADDR);
        return ESP_ERR_NOT_FOUND;
    }

    int16_t discard = 0;
    rd(REG_INC_ENCODER, &discard, sizeof(discard));   /* clear counts accrued before we booted */
    led(0, 0, 8);

    const esp_timer_create_args_t a = { .callback = tick, .name = "scroll" };
    esp_timer_create(&a, &s_tick);
    esp_timer_start_periodic(s_tick, POLL_MS * 1000ULL);
    ESP_LOGI(TAG, "Unit Scroll up @0x%02x (fw %u), %d counts per page", SCROLL_ADDR, fw,
             CONFIG_ZIGNODE_SCROLL_COUNTS_PER_STEP);
    return ESP_OK;
}

const zn_module_t zn_mod_scroll = { .name = "scroll", .init = scroll_init };

#endif /* CONFIG_ZIGNODE_ENABLE_SCROLL && BOARD_HAS_I2C */
