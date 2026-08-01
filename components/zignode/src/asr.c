/*
 * asr.c — M5Stack Unit ASR (U194): offline speech recognition on the second port, as UART.
 *
 * A CI-03T (Chipintelli) module with its own microphone, echo cancellation and speaker, running
 * M5Stack's firmware. It free-runs: no handshake, no enable frame, nothing to configure. From
 * power-up it pushes one frame every time it recognises one of its 42 built-in words, and that is
 * the entire protocol in this direction:
 *
 *     AA 55 <id> 55 AA              recognition; the id is the only variable byte
 *     AA 55 <id> <payload> 55 AA    an undocumented 6-byte variant M5's own parser also accepts
 *
 * Framing verified three ways before any of this was written: M5's parser (M5Unit-ASR
 * src/unit_asr.cpp:63), its transmitter (:115), and the literal "AA 55 <ID> 55 AA" printed in the
 * UART0-output column of every row of UNIT-ASR-Command_EN.pdf. There is no checksum and no length
 * field, so a single flipped bit turns one valid frame into a different valid frame — which is
 * why voice can only ever start a TIMED run here, never latch the pump on.
 *
 * The framing is symmetric, but only one host->unit id is documented: 0xFE, the factory command,
 * on which the unit speaks a fixed greeting and echoes the frame back. That is used below as a
 * boot-time wiring probe. It is NOT text-to-speech — there is no way to make this unit say
 * arbitrary text; extra phrases require regenerated firmware and a reflash.
 *
 * Wiring, the one thing that is easy to get backwards: the Grove labels are written from the
 * UNIT's point of view, the opposite of M5's usual PORT.C convention. YELLOW is its "UART_RX",
 * i.e. its input, so it goes to OUR TX (D6); WHITE is its output and goes to our RX (D7). It
 * needs 5V (250 mA peak with the speaker) while its logic is 3V3 straight off the connector,
 * with no level shifter anywhere on the schematic.
 *
 * There is no "water", "pump" or "fan" word among the built-ins — the only appliance nouns are
 * the lights — so watering is driven by the generic operation words, and the spoken numbers pick
 * a dose length.
 *
 * The port2 UART is configured here rather than in a shared helper because this is its only user;
 * a second serial peripheral is when that becomes worth extracting.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "zn_module.h"
#include "zn_internal.h"

/* The second term is not decoration: CONFIG_ZIGNODE_PORT2_UART_TX_GPIO and friends only exist
 * while the port is in UART mode, so without it a stale sdkconfig turns into a wall of
 * undefined-symbol errors instead of a module that simply is not built. */
#if CONFIG_ZIGNODE_ENABLE_ASR && CONFIG_ZIGNODE_PORT2_UART

#include "asr.h"
#include "pump_control.h"
#include "moisture.h"
#include "oled.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#if CONFIG_ZIGNODE_PORT2_UART_BAUD != 115200
#  warning "Unit ASR is fixed at 115200 8N1 (UNIT_ASR_BAUD, M5Unit-ASR src/unit_asr.hpp:23) and " \
           "cannot be reconfigured — at any other ZIGNODE_PORT2_UART_BAUD it will look dead."
#endif

static const char *TAG = "asr";

/* ---- framing. Each constant is one grep away from its source — M5's parser checks exactly
 * data[0]==0xAA && data[1]==0x55 && data[3]==0x55 && data[4]==0xAA — because a wrong value here
 * produces silence, and silence is also what an unplugged unit produces. Named so a serial
 * capture can be compared against them without reading the parser. ---- */
#define ASR_HDR0        0xAA
#define ASR_HDR1        0x55
#define ASR_TAIL0       0x55
#define ASR_TAIL1       0xAA
#define ASR_FRAME_MIN   5
#define ASR_FRAME_MAX   6          /* the payload variant; only 0x45 is known to use it */

/* ---- the command ids this file acts on. The rest are in CMDS[] for the log line only. ---- */
#define ASR_WAKE        0xFF       /* "hi, M five" — the unit answers "I'm here"  */
#define ASR_HI_ASR      0x31       /* so does "hi, A S R" ...                     */
#define ASR_HELLO       0x32       /* ... and "hello"                             */
#define ASR_OPEN        0x10
#define ASR_CLOSE       0x11
#define ASR_START       0x12
#define ASR_STOP        0x13
#define ASR_TURN_ON     0x14
#define ASR_TURN_OFF    0x15
#define ASR_PAUSE       0x17
#define ASR_ZERO        0x20
#define ASR_NINE        0x29
#define ASR_OK          0x30
#define ASR_FW_VERSION  0x45
#define ASR_FACTORY     0xFE       /* host-sent only; not a spoken word           */

#define ASR_UART        UART_NUM_1 /* not UART0: that is where the console lands if the
                                    * USB-Serial-JTAG one is ever turned off      */
#define ASR_RX_BUF      256        /* the driver requires more than the 128-byte hardware FIFO */
#define ASR_GAP_MS      2          /* see read_uart()                             */
#define ASR_PROBE_MS    1500
#define ASR_REPEAT_MS   750
#define ASR_HEXDUMP_MIN_GAP_MS 500   /* see read_uart(): a floating line is a byte source */

static bool     s_open;            /* the UART came up; the task is listening     */
static bool     s_seen;            /* at least one well-formed frame has arrived  */
static uint8_t  s_buf[ASR_FRAME_MAX];
static uint8_t  s_n;
static uint8_t  s_id;
static int64_t  s_id_us;
static int64_t  s_wake_us;
static uint32_t s_count;
static uint32_t s_stray;

/* Recent recognitions for the Voice page. A ring rather than a shifted array so the push stays a
 * couple of stores: it runs on the UART task, and the display reads it from the timer task. */
static struct { uint8_t id; int64_t us; } s_hist[ZN_ASR_HIST];
static uint8_t s_hist_w;      /* next slot to write */
static uint8_t s_hist_n;      /* how many are valid (saturates at ZN_ASR_HIST) */

/* The 42 built-ins, verbatim from UNIT-ASR-Command_EN.pdf (identical to the std::map in
 * M5Unit-ASR src/unit_asr.hpp). Kept whole rather than trimmed to the ids acted on below: a log
 * line reading "next" instead of "0x1b" is the difference between a misfire you can explain and
 * one you cannot. 0x50-0x5a are in M5's map but bracketed "Only for Module ASR" — GPIO commands
 * on the other form factor, absent here, so they are absent from this table too. 0x00 is M5's
 * "unknown command word" sentinel and is never transmitted, which is what makes it usable as
 * "nothing heard yet". */
static const struct { uint8_t id; const char *text; } CMDS[] = {
    { 0xFF, "hi, M five"          }, { 0xFE, "factory command"      },
    { 0x01, "up"                  }, { 0x02, "down"                 }, { 0x03, "left"       },
    { 0x04, "turn left"           }, { 0x05, "right"                }, { 0x06, "turn right" },
    { 0x07, "forward"             }, { 0x08, "front"                }, { 0x09, "backward"   },
    { 0x0A, "back"                },
    { 0x10, "open"                }, { 0x11, "close"                }, { 0x12, "start"      },
    { 0x13, "stop"                }, { 0x14, "turn on"              }, { 0x15, "turn off"   },
    { 0x16, "play"                }, { 0x17, "pause"                },
    { 0x18, "turn on the lights"  }, { 0x19, "turn off the lights"  },
    { 0x1A, "previous"            }, { 0x1B, "next"                 },
    { 0x20, "zero"                }, { 0x21, "one"                  }, { 0x22, "two"        },
    { 0x23, "three"               }, { 0x24, "four"                 }, { 0x25, "five"       },
    { 0x26, "six"                 }, { 0x27, "seven"                }, { 0x28, "eight"      },
    { 0x29, "nine"                },
    { 0x30, "ok"                  }, { 0x31, "hi, A S R"            }, { 0x32, "hello"      },
    { 0x40, "increase volume"     }, { 0x41, "decrease volume"      },
    { 0x42, "maximum volume"      }, { 0x43, "medium volume"        }, { 0x44, "minimum volume" },
    { 0x45, "check firmware version" },
};

static const char *phrase(uint8_t id)
{
    for (size_t i = 0; i < sizeof CMDS / sizeof CMDS[0]; i++)
        if (CMDS[i].id == id) return CMDS[i].text;
    return NULL;
}

/* ---- actions -------------------------------------------------------------------------------
 * Everything here goes through pump_control.h, the same choke-point the web panel and the Zigbee
 * On/Off command use. Nothing in this file touches a GPIO, so the min-off cooldown, the dry-run
 * gate, the OTA inhibit and the hard max-runtime watchdog apply to a spoken command exactly as
 * they do to a tapped button — a voice link with no checksum is the last place to add a bypass. */

static bool wake_fresh(void)
{
#if CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S > 0
    /* The unit already requires its own keyword before it reports anything. This is a second lock
     * on the same door, and it is here because the link carries no checksum: one corrupted byte
     * pair that happens to frame as "turn on" then still cannot reach the pump on its own. */
    return s_wake_us != 0 &&
           esp_timer_get_time() - s_wake_us <= (int64_t)CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S * 1000000;
#else
    return true;
#endif
}

static void dose(unsigned secs)
{
    if (!wake_fresh()) {
        ESP_LOGW(TAG, "start ignored: no wake word in the last %ds",
                 CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S);
        return;
    }

    /* zn_pump_run_for(manual=true) is precisely the call the panel's "Run N s" makes: a spoken
     * dose is a human dose, so it skips the min-off cooldown as the ON button does. Voice never
     * calls zn_pump_set(true) — an untimed ON from a misheard word would water until the
     * max-runtime cap tripped, with nobody in the room aware it had started. run_for() clamps
     * secs to that cap AND measures it from when the run began, so neither a number this file
     * works out nor the same word heard again a second later can walk a run past the limit. */
    esp_err_t e = zn_pump_run_for((uint16_t)secs, true);
    if (e == ESP_OK) ESP_LOGI(TAG, "watering for %us", secs);
    else ESP_LOGW(TAG, "refused: %s (pump flags 0x%02x)", esp_err_to_name(e),
                  zn_pump_status_flags());
}

static void stop(void)
{
    /* Not gated by the wake window, and not conditional on zn_pump_is_on(): refusing to stop is
     * not a safety feature, and an unconditional OFF is idempotent at the choke-point. */
    zn_pump_set(false);
    ESP_LOGI(TAG, "pump off");
}

static void status(void)
{
    const int m = zn_moisture_read_percent();
    char soil[12] = "n/a";
    if (m >= 0) snprintf(soil, sizeof soil, "%d%%", m);

    if (zn_pump_is_on())
        ESP_LOGI(TAG, "status: watering, %us left, soil %s",
                 (unsigned)zn_pump_remaining_s(), soil);
    else
        ESP_LOGI(TAG, "status: idle, %us watered today, soil %s",
                 (unsigned)zn_pump_today_all_s(), soil);

    /* The answer cannot go back the way the question came: 0xFE plays one fixed phrase and there
     * is no TTS on this unit, so it goes where a person can read it instead. */
    zn_oled_page_home();
}

static void act(uint8_t id)
{
    /* Numbers pick a dose: "five" waters for five steps. Bounded twice over — by the step being a
     * build-time setting and by run_for()'s clamp to the max-runtime cap. */
    if (id > ASR_ZERO && id <= ASR_NINE) {
        dose((unsigned)(id - ASR_ZERO) * CONFIG_ZIGNODE_ASR_NUMBER_STEP_S);
        return;
    }

    switch (id) {
    case ASR_WAKE: case ASR_HI_ASR: case ASR_HELLO:
        /* All three make the unit answer "I'm here", so all three count as the wake that opens
         * the window — the greetings are not decoration, they are alternative wake words. */
        s_wake_us = esp_timer_get_time();
        zn_oled_page_home();
        break;

    case ASR_TURN_ON: case ASR_START: case ASR_OPEN:
        dose(CONFIG_ZIGNODE_ASR_DOSE_S);
        break;

    case ASR_TURN_OFF: case ASR_STOP: case ASR_CLOSE: case ASR_PAUSE: case ASR_ZERO:
        stop();
        break;

    case ASR_OK:
        /* The built-in vocabulary has no word for "status"; "ok" is the closest thing in it and
         * is otherwise inert, so it is the one worth spending. */
        status();
        break;

    default:
        break;   /* heard and named in the log, but this node has no lights and does not move */
    }
}

/* ---- frame assembly ------------------------------------------------------------------------
 * Byte at a time with a real resync, which M5's own driver does NOT do: its update() reads five
 * bytes blindly and drops the group on a mismatch without ever hunting for the preamble, so a
 * single lost or extra byte wedges it semi-permanently. A speech unit emits bursts at
 * unpredictable times into a stream that nothing else delimits; that failure is a matter of when,
 * not whether. */

static void shift(void)
{
    s_stray++;
    if (--s_n) memmove(s_buf, s_buf + 1, s_n);
}

static void recognised(uint8_t id, int payload)
{
    const int64_t now = esp_timer_get_time();
    s_seen = true;

    if (id == ASR_FACTORY) {                  /* our own boot probe, coming back */
        ESP_LOGI(TAG, "factory-command echo — TX and RX both reach the unit");
        return;
    }

    /* The unit speaks its canned reply on every recognition and hears itself doing it. The
     * on-board AEC usually swallows that; this catches the times it does not, and equally a frame
     * duplicated on a link that has no checksum with which to reject the copy. */
    if (id == s_id && now - s_id_us < ASR_REPEAT_MS * 1000) return;

    s_id    = id;
    s_id_us = now;
    s_count++;

    /* Written before act(id), so a word that goes on to be REFUSED still shows up on the Voice
     * page. "I said it and nothing happened" is exactly the case that page has to answer, and it
     * cannot if the log only records the words that worked. */
    s_hist[s_hist_w].id = id;
    s_hist[s_hist_w].us = now;
    s_hist_w = (uint8_t)((s_hist_w + 1) % ZN_ASR_HIST);
    if (s_hist_n < ZN_ASR_HIST) s_hist_n++;

    const char *txt = phrase(id);
    if (txt) ESP_LOGI(TAG, "heard \"%s\" (0x%02x)", txt, id);
    else     ESP_LOGI(TAG, "heard 0x%02x — not one of the 42 built-ins (regenerated firmware?)",
                      id);
    if (id == ASR_FW_VERSION && payload >= 0)
        ESP_LOGI(TAG, "unit firmware version %d", payload);

    /* No zn_broadcast() here: zn_event.h has no event that means "a word was recognised", and
     * inventing one would be an edit to the shared event type for a single producer. Anything a
     * word actually does is a pump transition, and pump_control's state callback already turns
     * that into a ZN_EV_PUMP broadcast, so the LED, the beeper and the display react to a spoken
     * dose exactly as they do to a tapped button. */
    act(id);
}

static void feed(uint8_t b)
{
    /* Every exit from the loop below leaves at most ASR_FRAME_MAX-1 bytes buffered, which is what
     * keeps this store in range without a bounds test in the hot path. */
    s_buf[s_n++] = b;

    /* Loop rather than return after a mismatch: the byte that invalidated this candidate may be
     * the first byte of the next one, and dropping the whole buffer is exactly how M5's parser
     * loses the stream. */
    for (;;) {
        if (s_n == 0)                  return;
        if (s_buf[0] != ASR_HDR0)    { shift(); continue; }
        if (s_n < 2)                   return;
        if (s_buf[1] != ASR_HDR1)    { shift(); continue; }
        if (s_n < ASR_FRAME_MIN)       return;

        if (s_buf[3] == ASR_TAIL0 && s_buf[4] == ASR_TAIL1) {
            recognised(s_buf[2], -1);
            s_n = 0;
            return;
        }

        /* The 6-byte variant puts its payload where the 5-byte tail would be, so the two can only
         * be told apart once the sixth byte is in. M5's getFirmwareVersion() reads its answer from
         * exactly this form, while the PDF documents 0x45 as replying with the plain 5-byte one;
         * that conflict is unresolved upstream, so both are accepted. */
        if (s_n < ASR_FRAME_MAX)       return;
        if (s_buf[4] == ASR_TAIL0 && s_buf[5] == ASR_TAIL1) {
            recognised(s_buf[2], s_buf[3]);
            s_n = 0;
            return;
        }

        ESP_LOGD(TAG, "no frame in %02x %02x %02x %02x %02x %02x — dropping a byte to resync",
                 s_buf[0], s_buf[1], s_buf[2], s_buf[3], s_buf[4], s_buf[5]);
        shift();
    }
}

/* ---- the listener ---- */

/* The framing is symmetric, so this can address any id — but only two are ever used, and for
 * different reasons. 0xFE is the one host->unit command M5 documents. A volume id is sent on the
 * explicit understanding that it is UNDOCUMENTED in that direction (see ZIGNODE_ASR_VOLUME): it
 * costs five bytes and its failure mode is that nothing happens, which is a fair trade for not
 * having to shout "minimum volume" at a device after every power cut. */
static void send(uint8_t id)
{
    const uint8_t f[ASR_FRAME_MIN] = { ASR_HDR0, ASR_HDR1, id, ASR_TAIL0, ASR_TAIL1 };
    uart_write_bytes(ASR_UART, f, sizeof f);
}

/* Resolved here rather than at the call site so the #if lives in one place — the volume choice is
 * four Kconfig bools, and a bool that is `n` is not defined at all. */
#if CONFIG_ZIGNODE_ASR_VOL_MIN
#  define ASR_VOL_ID  0x44
#  define ASR_VOL_TXT "minimum"
#elif CONFIG_ZIGNODE_ASR_VOL_MED
#  define ASR_VOL_ID  0x43
#  define ASR_VOL_TXT "medium"
#elif CONFIG_ZIGNODE_ASR_VOL_MAX
#  define ASR_VOL_ID  0x42
#  define ASR_VOL_TXT "maximum"
#endif

static void read_uart(TickType_t wait)
{
    uint8_t buf[32];
    if (uart_read_bytes(ASR_UART, buf, 1, wait) != 1) return;

    /* Once the first byte has landed the rest of a frame is under half a millisecond behind it at
     * 115200. Waiting that out costs nothing and keeps a whole frame inside one chunk, which is
     * what makes the hexdump below readable as frames rather than as a byte per line. */
    int n = 1;
    int more = uart_read_bytes(ASR_UART, buf + 1, sizeof buf - 1, pdMS_TO_TICKS(ASR_GAP_MS));
    if (more > 0) n += more;

#if CONFIG_ZIGNODE_ASR_HEXDUMP
    /* Before any framing is applied, because during a first bring-up the question is "is it saying
     * anything at all" — and a wrong framing constant and a dead unit are the same observation
     * everywhere else in this file.
     *
     * Throttled, because the case this exists to diagnose includes "nothing is connected", and an
     * unconnected input is not quiet — it floats, and floats produce bytes without end. Unthrottled
     * this turned a diagnostic aid into a log flood that outran the console. One dump per interval
     * still answers the question it was added for. */
    {
        static int64_t s_last_dump_us;
        const int64_t now_us = esp_timer_get_time();
        if (now_us - s_last_dump_us >= ASR_HEXDUMP_MIN_GAP_MS * 1000) {
            s_last_dump_us = now_us;
            ESP_LOG_BUFFER_HEX_LEVEL(TAG, buf, n, ESP_LOG_INFO);
        }
    }
#endif

    for (int i = 0; i < n; i++) feed(buf[i]);
}

static void asr_task(void *arg)
{
    (void)arg;

#if CONFIG_ZIGNODE_ASR_BOOT_PROBE
    /* The only documented host->unit command. The unit speaks a fixed greeting AND echoes the
     * frame, and having both halves is what separates the two wiring mistakes: no greeting means
     * our TX never reaches it, a greeting with no echo means its TX never comes back. The verdict
     * is logged and nothing more — the unit free-runs, so a failed probe is no reason to stop
     * listening (it may be the probe's direction that is broken, not the reporting one). */
    send(ASR_FACTORY);
    const int64_t deadline = esp_timer_get_time() + ASR_PROBE_MS * 1000;
    while (!s_seen && esp_timer_get_time() < deadline) read_uart(pdMS_TO_TICKS(50));
    if (!s_seen)
        ESP_LOGW(TAG, "no echo of the factory command in %dms — check TX GPIO%d goes to the "
                      "YELLOW wire, RX GPIO%d to the WHITE one, and that the unit has 5V",
                 ASR_PROBE_MS, CONFIG_ZIGNODE_PORT2_UART_TX_GPIO,
                 CONFIG_ZIGNODE_PORT2_UART_RX_GPIO);
#endif

#ifdef ASR_VOL_ID
    /* After the probe, not before: the probe's own greeting is the loudest thing the unit says, and
     * it is also the thing being listened for — turning the volume down first would make a working
     * link harder to confirm by ear.
     *
     * Logged as REQUESTED, not as set. There is no acknowledgement for this and no register to read
     * back, so claiming it took effect would be exactly the kind of unverified success this
     * firmware tries not to print. */
    send(ASR_VOL_ID);
    ESP_LOGI(TAG, "requested %s volume (0x%02x) — undocumented host->unit command, verify by ear",
             ASR_VOL_TXT, ASR_VOL_ID);
#endif

    for (;;) read_uart(portMAX_DELAY);
}

/* ---- public ---- */

bool zn_asr_present(void) { return s_open && s_seen; }

bool zn_asr_read(zn_asr_t *out)
{
    if (!s_open) return false;
    if (out) {
        const int64_t at = s_id_us;        /* one read: the task can update it under us */
        out->id    = s_id;
        out->text  = phrase(s_id);
        out->age_s = at ? (uint32_t)((esp_timer_get_time() - at) / 1000000) : 0;
        out->count = s_count;
        out->stray = s_stray;
    }
    return true;
}

int zn_asr_history(zn_asr_hist_t *out, int max)
{
    if (!out || max <= 0) return 0;

    /* Snapshot the ring's cursor and depth ONCE. The UART task can push while this walks, and
     * re-reading s_hist_w mid-loop would let a new entry shift the window under us — the same
     * entry twice, or a slot skipped. A snapshot can go one entry stale instead, which on a page
     * that repaints every second is invisible. */
    const uint8_t w = s_hist_w, n = s_hist_n;
    const int64_t now = esp_timer_get_time();

    int k = 0;
    for (int i = 0; i < n && k < max; i++) {
        const int slot = ((int)w - 1 - i + 2 * ZN_ASR_HIST) % ZN_ASR_HIST;
        out[k].id    = s_hist[slot].id;
        out[k].text  = phrase(s_hist[slot].id);
        out[k].age_s = (uint32_t)((now - s_hist[slot].us) / 1000000);
        k++;
    }
    return k;
}

bool zn_asr_probe(void)
{
    if (!s_open) return false;
    /* Write only. The reply is picked up by the listener task like any other frame, which is what
     * makes this safe to call from the display: it never waits on the wire. The Voice page shows the
     * answer as it always does — the echo is a recognition, so `heard` ticks up and the state line
     * flips to "listening" on the next repaint. */
    send(ASR_FACTORY);
    ESP_LOGI(TAG, "probe sent (AA 55 FE 55 AA)");
    return true;
}

bool zn_asr_wake_gated(void) { return CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S > 0; }

uint16_t zn_asr_wake_left_s(void)
{
#if CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S > 0
    if (s_wake_us == 0) return 0;
    const int64_t left = (int64_t)CONFIG_ZIGNODE_ASR_WAKE_WINDOW_S * 1000000
                       - (esp_timer_get_time() - s_wake_us);
    return left > 0 ? (uint16_t)(left / 1000000 + 1) : 0;
#else
    return 0;
#endif
}

static esp_err_t asr_init(void)
{
    const uart_config_t cfg = {
        .baud_rate  = CONFIG_ZIGNODE_PORT2_UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t e = uart_driver_install(ASR_UART, ASR_RX_BUF, 0, 0, NULL, 0);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install: %s", esp_err_to_name(e));
        return e;
    }
    if ((e = uart_param_config(ASR_UART, &cfg)) != ESP_OK ||
        (e = uart_set_pin(ASR_UART, CONFIG_ZIGNODE_PORT2_UART_TX_GPIO,
                          CONFIG_ZIGNODE_PORT2_UART_RX_GPIO,
                          UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE)) != ESP_OK) {
        uart_driver_delete(ASR_UART);
        ESP_LOGE(TAG, "port 2 UART setup failed: %s", esp_err_to_name(e));
        return e;
    }
    s_open = true;

    /* A task of its own, not an esp_timer callback: the timer task also repaints the display and
     * polls the scroll wheel every 60-100 ms, and this one blocks on the UART indefinitely. */
    /* 8 KB, not 4. The work this task does is trivial, but the LOGGING is not: ESP_LOG goes through
     * vprintf, which on RISC-V takes well over a kilobyte of stack on its own, and the hexdump path
     * nests another ESP_LOG inside a loop. 4 KB survived a bench where the unit was attached and the
     * line was quiet, then overflowed the moment the same firmware ran on a board with NOTHING on
     * D6/D7: a floating input is not silent, it is a byte source, and every byte took the log path.
     * The fault surfaced as a stack-protection panic inside newlib's lock, with the TCB overwritten
     * far enough that even the task name in the dump was garbage. */
    if (xTaskCreate(asr_task, "asr", 8192, NULL, 5, NULL) != pdPASS) {
        uart_driver_delete(ASR_UART);
        s_open = false;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Unit ASR on port 2: TX GPIO%d -> yellow, RX GPIO%d <- white, %d 8N1; "
                  "dose %ds, %ds per spoken number",
             CONFIG_ZIGNODE_PORT2_UART_TX_GPIO, CONFIG_ZIGNODE_PORT2_UART_RX_GPIO,
             CONFIG_ZIGNODE_PORT2_UART_BAUD, CONFIG_ZIGNODE_ASR_DOSE_S,
             CONFIG_ZIGNODE_ASR_NUMBER_STEP_S);
    return ESP_OK;
}

const zn_module_t zn_mod_asr = { .name = "asr", .init = asr_init };

#else  /* not built — callers stay unconditional */

#include "asr.h"
bool     zn_asr_present(void)       { return false; }
bool     zn_asr_read(zn_asr_t *out) { (void)out; return false; }
int      zn_asr_history(zn_asr_hist_t *out, int max) { (void)out; (void)max; return 0; }
bool     zn_asr_probe(void)         { return false; }
uint16_t zn_asr_wake_left_s(void)   { return 0; }
bool     zn_asr_wake_gated(void)    { return false; }

#endif /* CONFIG_ZIGNODE_ENABLE_ASR && CONFIG_ZIGNODE_PORT2_UART */
