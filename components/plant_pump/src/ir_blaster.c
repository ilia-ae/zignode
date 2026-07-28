/*
 * ir_blaster.c — NEC IR transmitter on the on-board IR LED (pp_board()->ir = GPIO3).
 *
 * RMT TX channel @ 1 MHz resolution (1 tick = 1 us) with a 38 kHz / 33 %-duty
 * carrier applied on the "mark" level. A copy+bytes RMT encoder builds the NEC
 * frame (9 ms leading burst, 4.5 ms space, LSB-first bytes, 560 us end burst).
 *
 * The NEC encoder below is lifted almost verbatim from the ESP-IDF example
 * examples/peripherals/rmt/ir_nec_transceiver (Espressif, Apache-2.0); its SPDX
 * header is preserved on that block. Everything else — channel/carrier bring-up,
 * the mutex-guarded blocking send wrappers, pp_ir_send_raw and the disabled-build
 * stubs — is our own (MIT). See THIRD_PARTY_NOTICES.md.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "ir_blaster.h"
#include "sdkconfig.h"
#include "pp_internal.h"

#if CONFIG_PLANT_PUMP_ENABLE_IR

#include "board.h"

#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"
#include "esp_check.h"
#include "esp_attr.h"     /* IRAM_ATTR */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "ir_blaster";

#define IR_RESOLUTION_HZ    1000000    /* 1 MHz -> 1 RMT tick == 1 microsecond */
#define IR_CARRIER_HZ       38000      /* NEC sub-carrier                       */
#define IR_CARRIER_DUTY     0.33f      /* ~1/3 duty                             */
#define IR_MEM_BLOCK_SYMS   48         /* ESP32-H2 RMT = 48 words/channel. Must be <=48 so the
                                          RGB pixel (also RMT TX) and IR each fit in ONE of the
                                          chip's only 2 TX channels; 64 forced a 2nd block and
                                          left IR with "no free tx channels". NEC streams, so 48
                                          is plenty. */
#define IR_TX_QUEUE_DEPTH   4
#define IR_RAW_MAX_DURS     512        /* cap pp_ir_send_raw input                 */
#define IR_RMT_MAX_TICKS    0x7FFF     /* 15-bit RMT duration field             */

/* ======================================================================== *
 *  IR NEC RMT encoder
 *
 *  Adapted (near-verbatim) from the ESP-IDF example
 *  examples/peripherals/rmt/ir_nec_transceiver/main/ir_nec_encoder.{c,h}.
 *
 *  SPDX-FileCopyrightText: 2021-2022 Espressif Systems (Shanghai) CO LTD
 *  SPDX-License-Identifier: Apache-2.0
 * ======================================================================== */

typedef struct {
    uint16_t address;
    uint16_t command;
} ir_nec_scan_code_t;

typedef struct {
    uint32_t resolution; /* Encoder resolution, in Hz */
} ir_nec_encoder_config_t;

typedef struct {
    rmt_encoder_t base;           /* the base "class", declares the standard encoder interface */
    rmt_encoder_t *copy_encoder;  /* copy_encoder encodes the leading and ending pulse          */
    rmt_encoder_t *bytes_encoder; /* bytes_encoder encodes the address and command data         */
    rmt_symbol_word_t nec_leading_symbol;
    rmt_symbol_word_t nec_ending_symbol;
    int state;
} rmt_ir_nec_encoder_t;

IRAM_ATTR static size_t rmt_encode_ir_nec(rmt_encoder_t *encoder, rmt_channel_handle_t channel,
                                const void *primary_data, size_t data_size,
                                rmt_encode_state_t *ret_state)
{
    rmt_ir_nec_encoder_t *nec_encoder = __containerof(encoder, rmt_ir_nec_encoder_t, base);
    rmt_encode_state_t session_state = RMT_ENCODING_RESET;
    rmt_encode_state_t state = RMT_ENCODING_RESET;
    size_t encoded_symbols = 0;
    ir_nec_scan_code_t *scan_code = (ir_nec_scan_code_t *)primary_data;
    rmt_encoder_handle_t copy_encoder = nec_encoder->copy_encoder;
    rmt_encoder_handle_t bytes_encoder = nec_encoder->bytes_encoder;
    switch (nec_encoder->state) {
    case 0: // send leading code
        encoded_symbols += copy_encoder->encode(copy_encoder, channel, &nec_encoder->nec_leading_symbol,
                                                sizeof(rmt_symbol_word_t), &session_state);
        if (session_state & RMT_ENCODING_COMPLETE) {
            nec_encoder->state = 1;
        }
        if (session_state & RMT_ENCODING_MEM_FULL) {
            state |= RMT_ENCODING_MEM_FULL;
            goto out;
        }
    // fall-through
    case 1: // send address
        encoded_symbols += bytes_encoder->encode(bytes_encoder, channel, &scan_code->address, sizeof(uint16_t), &session_state);
        if (session_state & RMT_ENCODING_COMPLETE) {
            nec_encoder->state = 2;
        }
        if (session_state & RMT_ENCODING_MEM_FULL) {
            state |= RMT_ENCODING_MEM_FULL;
            goto out;
        }
    // fall-through
    case 2: // send command
        encoded_symbols += bytes_encoder->encode(bytes_encoder, channel, &scan_code->command, sizeof(uint16_t), &session_state);
        if (session_state & RMT_ENCODING_COMPLETE) {
            nec_encoder->state = 3;
        }
        if (session_state & RMT_ENCODING_MEM_FULL) {
            state |= RMT_ENCODING_MEM_FULL;
            goto out;
        }
    // fall-through
    case 3: // send ending code
        encoded_symbols += copy_encoder->encode(copy_encoder, channel, &nec_encoder->nec_ending_symbol,
                                                sizeof(rmt_symbol_word_t), &session_state);
        if (session_state & RMT_ENCODING_COMPLETE) {
            nec_encoder->state = RMT_ENCODING_RESET;
            state |= RMT_ENCODING_COMPLETE;
        }
        if (session_state & RMT_ENCODING_MEM_FULL) {
            state |= RMT_ENCODING_MEM_FULL;
            goto out;
        }
    }
out:
    *ret_state = state;
    return encoded_symbols;
}

static esp_err_t rmt_del_ir_nec_encoder(rmt_encoder_t *encoder)
{
    rmt_ir_nec_encoder_t *nec_encoder = __containerof(encoder, rmt_ir_nec_encoder_t, base);
    rmt_del_encoder(nec_encoder->copy_encoder);
    rmt_del_encoder(nec_encoder->bytes_encoder);
    free(nec_encoder);
    return ESP_OK;
}

IRAM_ATTR static esp_err_t rmt_ir_nec_encoder_reset(rmt_encoder_t *encoder)
{
    rmt_ir_nec_encoder_t *nec_encoder = __containerof(encoder, rmt_ir_nec_encoder_t, base);
    rmt_encoder_reset(nec_encoder->copy_encoder);
    rmt_encoder_reset(nec_encoder->bytes_encoder);
    nec_encoder->state = RMT_ENCODING_RESET;
    return ESP_OK;
}

static esp_err_t rmt_new_ir_nec_encoder(const ir_nec_encoder_config_t *config, rmt_encoder_handle_t *ret_encoder)
{
    esp_err_t ret = ESP_OK;
    rmt_ir_nec_encoder_t *nec_encoder = NULL;
    ESP_GOTO_ON_FALSE(config && ret_encoder, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");
    nec_encoder = rmt_alloc_encoder_mem(sizeof(rmt_ir_nec_encoder_t));
    ESP_GOTO_ON_FALSE(nec_encoder, ESP_ERR_NO_MEM, err, TAG, "no mem for ir nec encoder");
    nec_encoder->base.encode = rmt_encode_ir_nec;
    nec_encoder->base.del = rmt_del_ir_nec_encoder;
    nec_encoder->base.reset = rmt_ir_nec_encoder_reset;

    rmt_copy_encoder_config_t copy_encoder_config = {};
    ESP_GOTO_ON_ERROR(rmt_new_copy_encoder(&copy_encoder_config, &nec_encoder->copy_encoder), err, TAG, "create copy encoder failed");

    // construct the leading code and ending code with RMT symbol format
    nec_encoder->nec_leading_symbol = (rmt_symbol_word_t) {
        .level0 = 1,
        .duration0 = 9000ULL * config->resolution / 1000000,
        .level1 = 0,
        .duration1 = 4500ULL * config->resolution / 1000000,
    };
    nec_encoder->nec_ending_symbol = (rmt_symbol_word_t) {
        .level0 = 1,
        .duration0 = 560 * config->resolution / 1000000,
        .level1 = 0,
        .duration1 = 0x7FFF,
    };

    rmt_bytes_encoder_config_t bytes_encoder_config = {
        .bit0 = {
            .level0 = 1,
            .duration0 = 560 * config->resolution / 1000000,  // T0H=560us
            .level1 = 0,
            .duration1 = 560 * config->resolution / 1000000,  // T0L=560us
        },
        .bit1 = {
            .level0 = 1,
            .duration0 = 560 * config->resolution / 1000000,  // T1H=560us
            .level1 = 0,
            .duration1 = 1690 * config->resolution / 1000000, // T1L=1690us
        },
    };
    ESP_GOTO_ON_ERROR(rmt_new_bytes_encoder(&bytes_encoder_config, &nec_encoder->bytes_encoder), err, TAG, "create bytes encoder failed");

    *ret_encoder = &nec_encoder->base;
    return ESP_OK;
err:
    if (nec_encoder) {
        if (nec_encoder->bytes_encoder) {
            rmt_del_encoder(nec_encoder->bytes_encoder);
        }
        if (nec_encoder->copy_encoder) {
            rmt_del_encoder(nec_encoder->copy_encoder);
        }
        free(nec_encoder);
    }
    return ret;
}

/* ============================ end vendored block ============================ */

/* ---- Our IR blaster: channel/carrier/encoder bring-up + guarded sends ---- */

static rmt_channel_handle_t s_tx_channel;   /* NULL until pp_ir_blaster_init() succeeds */
static rmt_encoder_handle_t s_nec_encoder;
static rmt_encoder_handle_t s_copy_encoder; /* for pp_ir_send_raw() */
static SemaphoreHandle_t    s_lock;         /* serializes the transmit + wait window */

esp_err_t pp_ir_blaster_init(void)
{
    esp_err_t ret = ESP_OK;   /* used by the ESP_GOTO_ON_ERROR cleanup path below */
    if (s_tx_channel) {
        return ESP_OK; /* already initialized (idempotent) */
    }

    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "mutex alloc failed");
    }

    rmt_tx_channel_config_t tx_cfg = {
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = IR_RESOLUTION_HZ,
        .mem_block_symbols = IR_MEM_BLOCK_SYMS,
        .trans_queue_depth = IR_TX_QUEUE_DEPTH,
        .gpio_num          = pp_board()->ir,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&tx_cfg, &s_tx_channel), TAG, "rmt_new_tx_channel failed");

    rmt_carrier_config_t carrier_cfg = {
        .duty_cycle   = IR_CARRIER_DUTY,
        .frequency_hz = IR_CARRIER_HZ,
        /* modulate the "1"/mark level; default polarity is active-high carrier */
    };
    ESP_GOTO_ON_ERROR(rmt_apply_carrier(s_tx_channel, &carrier_cfg), fail, TAG, "rmt_apply_carrier failed");

    ir_nec_encoder_config_t enc_cfg = { .resolution = IR_RESOLUTION_HZ };
    ESP_GOTO_ON_ERROR(rmt_new_ir_nec_encoder(&enc_cfg, &s_nec_encoder), fail, TAG, "nec encoder failed");

    rmt_copy_encoder_config_t copy_cfg = {};
    ESP_GOTO_ON_ERROR(rmt_new_copy_encoder(&copy_cfg, &s_copy_encoder), fail, TAG, "copy encoder failed");

    ESP_GOTO_ON_ERROR(rmt_enable(s_tx_channel), fail, TAG, "rmt_enable failed");

    ESP_LOGI(TAG, "IR NEC TX ready on GPIO%d (%d Hz carrier, %d Hz res)",
             (int)pp_board()->ir, IR_CARRIER_HZ, IR_RESOLUTION_HZ);
    return ESP_OK;

fail:
    if (s_copy_encoder) { rmt_del_encoder(s_copy_encoder); s_copy_encoder = NULL; }
    if (s_nec_encoder)  { rmt_del_encoder(s_nec_encoder);  s_nec_encoder  = NULL; }
    if (s_tx_channel)   { rmt_del_channel(s_tx_channel);   s_tx_channel   = NULL; }
    return ret;   /* the actual error captured by ESP_GOTO_ON_ERROR */
}

esp_err_t pp_ir_send_nec(uint16_t address, uint16_t command)
{
    ESP_RETURN_ON_FALSE(s_tx_channel && s_nec_encoder, ESP_ERR_INVALID_STATE, TAG, "not initialized");

    const ir_nec_scan_code_t scan = { .address = address, .command = command };
    const rmt_transmit_config_t tx_cfg = { .loop_count = 0 };

    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = rmt_transmit(s_tx_channel, s_nec_encoder, &scan, sizeof(scan), &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_tx_channel, portMAX_DELAY); /* block until on the wire */
    }
    xSemaphoreGive(s_lock);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NEC tx addr=0x%04X cmd=0x%04X failed: %s",
                 address, command, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "NEC tx addr=0x%04X cmd=0x%04X", address, command);
    }
    return err;
}

esp_err_t pp_ir_send_raw(const uint16_t *durations, size_t count)
{
    ESP_RETURN_ON_FALSE(s_tx_channel && s_copy_encoder, ESP_ERR_INVALID_STATE, TAG, "not initialized");
    ESP_RETURN_ON_FALSE(durations && count, ESP_ERR_INVALID_ARG, TAG, "empty raw frame");
    ESP_RETURN_ON_FALSE(count <= IR_RAW_MAX_DURS, ESP_ERR_INVALID_SIZE, TAG, "raw frame too long");

    /* Pack alternating mark(=carrier on, level 1) / space(=off, level 0) into RMT
     * symbols. Each rmt_symbol_word_t carries two durations. At 1 tick == 1 us the
     * duration fields hold microseconds directly (clamped to the 15-bit field). */
    size_t n_syms = (count + 1) / 2;
    rmt_symbol_word_t *syms = calloc(n_syms, sizeof(rmt_symbol_word_t));
    ESP_RETURN_ON_FALSE(syms, ESP_ERR_NO_MEM, TAG, "raw symbol alloc failed");

    for (size_t i = 0; i < count; i++) {
        uint32_t d = durations[i];
        if (d > IR_RMT_MAX_TICKS) {
            d = IR_RMT_MAX_TICKS;
        }
        rmt_symbol_word_t *s = &syms[i / 2];
        if ((i & 1) == 0) {           /* even index -> mark  (carrier on) */
            s->level0    = 1;
            s->duration0 = d;
        } else {                      /* odd index  -> space (carrier off) */
            s->level1    = 0;
            s->duration1 = d;
        }
    }
    /* calloc zero-fills, so a trailing odd mark already has a 0-duration space. */

    const rmt_transmit_config_t tx_cfg = { .loop_count = 0 };

    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = rmt_transmit(s_tx_channel, s_copy_encoder, syms, n_syms * sizeof(rmt_symbol_word_t), &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_tx_channel, portMAX_DELAY);
    }
    xSemaphoreGive(s_lock);

    free(syms);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "raw tx (%u durs) failed: %s", (unsigned)count, esp_err_to_name(err));
    }
    return err;
}

#else /* !CONFIG_PLANT_PUMP_ENABLE_IR — no-op stubs so the project still links */

esp_err_t pp_ir_blaster_init(void)
{
    return ESP_OK;
}

esp_err_t pp_ir_send_nec(uint16_t address, uint16_t command)
{
    (void)address;
    (void)command;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t pp_ir_send_raw(const uint16_t *durations, size_t count)
{
    (void)durations;
    (void)count;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif /* CONFIG_PLANT_PUMP_ENABLE_IR */

/* ---- module descriptor (v2 registry) ---- */
#if CONFIG_PLANT_PUMP_ENABLE_IR
#include "pp_module.h"
const pp_module_t pp_mod_ir = { .name = "ir", .init = pp_ir_blaster_init };
#endif
