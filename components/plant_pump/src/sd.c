/*
 * sd.c — microSD event/telemetry log (Seeed XIAO Expansion Base, SPI + FATFS).
 *
 * Purpose (per the operator): keep a REAL, timestamped log of pump activity — especially ON/OFF
 * and run duration — now that the RTC gives real time and the card gives room. Built to NOT wear
 * anything out:
 *   - the live log accumulates in a RAM ring; nothing is written per-event;
 *   - it is flushed to the card in BATCHES (buffer near full / on pump-OFF / every FLUSH_S), with
 *     one fsync per batch, so a power cut loses at most the last unflushed window;
 *   - files are DAILY (pump-YYYYMMDD.log) and roll at ROLL_BYTES; a boot-time prune keeps the
 *     newest KEEP_FILES so the card never fills silently.
 * The internal NVS event log keeps its own wear-safe debounced discipline; this is the detailed
 * store. OFF by default: on the Expansion Base the SD SPI pins overlap the pump pins, so enabling
 * it needs the pump-pin overrides (see Kconfig + docs/BOARDS.md).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "pp_module.h"
#include "pp_internal.h"
#include "board_pins.h"        /* BOARD_HAS_SD must be visible BEFORE the gate below */

#if CONFIG_PLANT_PUMP_ENABLE_SD && defined(BOARD_HAS_SD)

#include "board.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>        /* fsync, unlink */
#include <sys/stat.h>

static const char *TAG = "sd";

#define MOUNT       "/sd"
#define LOGDIR      MOUNT "/pumplog"
#define BUF_BYTES   2048          /* RAM accumulation before a forced flush   */
#define FLUSH_S     30            /* periodic batch flush                       */
#define ROLL_BYTES  (512 * 1024)  /* roll a daily file past this size           */
#define KEEP_FILES  60            /* newest N kept; older pruned at boot         */

static sdmmc_card_t     *s_card;
static SemaphoreHandle_t s_mtx;
static esp_timer_handle_t s_flush_timer;
static char   s_buf[BUF_BYTES];
static size_t s_len;
static int64_t s_on_us;           /* pump-ON timestamp, to log the run duration on OFF */

/* --- timestamp: wall clock if we have one, else uptime --- */
static void stamp(char *out, size_t n)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year >= 124) strftime(out, n, "%Y-%m-%d %H:%M:%S", &t);
    else snprintf(out, n, "+%llus", (unsigned long long)(esp_timer_get_time() / 1000000));
}

static void today_path(char *out, size_t n)
{
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year >= 124) strftime(out, n, LOGDIR "/pump-%Y%m%d.log", &t);
    else snprintf(out, n, LOGDIR "/pump-noclock.log");
}

/* Write the RAM buffer out as one batch. Caller must NOT hold s_mtx. */
static void flush(void)
{
    if (!s_card) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_len == 0) { xSemaphoreGive(s_mtx); return; }
    char path[96]; today_path(path, sizeof(path));

    /* size-roll: if the day's file is already large, move it aside first */
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= ROLL_BYTES) {
        char rolled[160]; char ts[24]; stamp(ts, sizeof(ts));
        for (char *p = ts; *p; p++) if (*p == ' ' || *p == ':') *p = '-';
        snprintf(rolled, sizeof(rolled), "%s.%s", path, ts);
        rename(path, rolled);
    }

    FILE *f = fopen(path, "a");
    if (f) {
        fwrite(s_buf, 1, s_len, f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        s_len = 0;
    } else {
        ESP_LOGW(TAG, "cannot open %s — dropping %u buffered bytes", path, (unsigned)s_len);
        s_len = 0;                                   /* avoid unbounded RAM growth on a bad card */
    }
    xSemaphoreGive(s_mtx);
}

static void flush_cb(void *arg) { (void)arg; flush(); }

/* Append a line to the RAM buffer; flush if it is getting full. */
static void logline(const char *fmt, ...)
{
    if (!s_card) return;
    char ts[24]; stamp(ts, sizeof(ts));
    char line[128];
    int n = snprintf(line, sizeof(line), "%s ", ts);
    va_list ap; va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof(line) - 1) n = sizeof(line) - 2;
    line[n++] = '\n';

    bool full;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_len + n < sizeof(s_buf)) { memcpy(s_buf + s_len, line, n); s_len += n; }
    full = (s_len > sizeof(s_buf) - 160);
    xSemaphoreGive(s_mtx);
    if (full) flush();
}

static void sd_on_event(const pp_event_t *ev)
{
    switch (ev->type) {
    case PP_EV_PUMP:
        if (ev->pump.on) {
            s_on_us = esp_timer_get_time();
            logline("PUMP ON flags=0x%02x", ev->pump.flags);
        } else {
            unsigned run = s_on_us ? (unsigned)((esp_timer_get_time() - s_on_us) / 1000000) : 0;
            s_on_us = 0;
            logline("PUMP OFF flags=0x%02x run=%us", ev->pump.flags, run);
            flush();                                 /* persist a completed run immediately */
        }
        break;
    case PP_EV_SCHED:     logline("AUTO %s", ev->sched.watering ? "start" : "stop"); break;
    case PP_EV_AUTO:      logline("automation %s", ev->automation.enabled ? "on" : "off"); break;
    default: break;
    }
}

/* Keep the newest KEEP_FILES logs; delete older ones (best-effort, once at boot). */
static void prune(void)
{
    DIR *d = opendir(LOGDIR);
    if (!d) return;
    char names[KEEP_FILES + 40][32];
    int cnt = 0;
    struct dirent *e;
    while ((e = readdir(d)) && cnt < (int)(sizeof(names) / sizeof(names[0]))) {
        if (e->d_name[0] == '.') continue;
        strncpy(names[cnt], e->d_name, sizeof(names[0]) - 1);
        names[cnt][sizeof(names[0]) - 1] = '\0';
        cnt++;
    }
    closedir(d);
    if (cnt <= KEEP_FILES) return;
    /* dated names sort chronologically as strings; delete the lexicographically smallest extras */
    for (int i = 0; i < cnt; i++)
        for (int j = i + 1; j < cnt; j++)
            if (strcmp(names[j], names[i]) < 0) { char t[32]; strcpy(t, names[i]); strcpy(names[i], names[j]); strcpy(names[j], t); }
    for (int i = 0; i < cnt - KEEP_FILES; i++) {
        char p[96]; snprintf(p, sizeof(p), LOGDIR "/%.31s", names[i]);
        unlink(p);
    }
}

static esp_err_t sd_init(void)
{
    const pp_board_t *b = pp_board();

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    spi_bus_config_t bus = {
        .mosi_io_num = b->sd_mosi, .miso_io_num = b->sd_miso, .sclk_io_num = b->sd_sck,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 4000,
    };
    esp_err_t e = spi_bus_initialize(host.slot, &bus, SDSPI_DEFAULT_DMA);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) { ESP_LOGW(TAG, "spi bus: %s", esp_err_to_name(e)); return e; }

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = b->sd_cs;
    slot.host_id = host.slot;

    esp_vfs_fat_sdmmc_mount_config_t mcfg = {
        .format_if_mount_failed = false, .max_files = 3, .allocation_unit_size = 16 * 1024,
    };
    e = esp_vfs_fat_sdspi_mount(MOUNT, &host, &slot, &mcfg, &s_card);
    if (e != ESP_OK) { ESP_LOGW(TAG, "mount failed: %s (no card?)", esp_err_to_name(e)); s_card = NULL; return e; }

    mkdir(LOGDIR, 0777);
    prune();
    s_mtx = xSemaphoreCreateMutex();

    const esp_timer_create_args_t a = { .callback = flush_cb, .name = "sd_flush" };
    esp_timer_create(&a, &s_flush_timer);
    esp_timer_start_periodic(s_flush_timer, (uint64_t)FLUSH_S * 1000000ULL);

    ESP_LOGI(TAG, "card mounted at %s (%lluMB)", MOUNT, ((uint64_t)s_card->csd.capacity * s_card->csd.sector_size) >> 20);
    logline("BOOT");
    return ESP_OK;
}

const pp_module_t pp_mod_sd = { .name = "sd", .init = sd_init, .on_event = sd_on_event };

#endif /* CONFIG_PLANT_PUMP_ENABLE_SD && BOARD_HAS_SD */
