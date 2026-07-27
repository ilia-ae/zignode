/*
 * web_ui.c — see web_ui.h. Only alive while the Wi-Fi maintenance window is open.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#include "web_ui.h"

#include "pp_internal.h"
#include "esp_log.h"

static const char *TAG = "web";

#if CONFIG_PLANT_PUMP_ENABLE_WIFI

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"

#include "pump_control.h"
#include "watering_engine.h"
#include "watering_program.h"
#include "wifi_window.h"
#include "event_log.h"
#include "plant_pump.h"

#define OTA_CHUNK 2048

static httpd_handle_t s_httpd;

/* ---- the page. Deliberately one small self-contained string: no CDN, no build step, and it
 * has to survive being served by a device with a few hundred KB of flash to spare. -------- */
static const char PAGE[] =
"<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>Plant pump</title><style>"
"body{font:15px/1.5 system-ui,sans-serif;margin:0;padding:1.2rem;max-width:34rem;"
"background:#10151b;color:#e7edf3}h1{font-size:1.1rem;margin:0 0 1rem}"
"table{width:100%;border-collapse:collapse;margin-bottom:1.2rem}"
"td{padding:.35rem 0;border-bottom:1px solid #22303d}td:last-child{text-align:right;color:#9fb3c8}"
"button{font:inherit;padding:.55rem 1rem;margin-right:.5rem;border:0;border-radius:.4rem;"
"background:#2b6cb0;color:#fff;cursor:pointer}button.off{background:#3a4553}"
"form{margin-top:1.2rem;padding-top:1rem;border-top:1px solid #22303d}"
"#msg{margin-top:.8rem;color:#7fd18b;min-height:1.2em}</style>"
"<h1>Plant pump <span id=ver></span></h1>"
"<table id=t></table>"
"<button onclick=pump(1)>Pump ON</button><button class=off onclick=pump(0)>Pump OFF</button>"
"<form id=f><b>Firmware update</b><br><input type=file id=fw accept='.bin'> "
"<button type=submit>Upload</button></form><div id=msg></div>"
"<script>"
"const R={0:'idle',1:'pulsing',2:'soaking',3:'standing down'};"
"const V={0:'none',1:'automation off',2:'boot grace',3:'pump busy',4:'no rule',5:'not due',"
"6:'no clock',7:'moisture stale',8:'not dry',9:'min gap',10:'daily budget',11:'rule budget',"
"12:'run limit',13:'pump refused'};"
"async function tick(){try{const s=await(await fetch('/api/status')).json();"
"ver.textContent='v'+s.version;t.innerHTML="
"row('Pump',s.pump?'ON':'off')+row('Automation',s.automation?'on':'off')+"
"row('Engine',R[s.engine]||s.engine)+row('Why idle',V[s.veto]||s.veto)+"
"row('Soil moisture',s.moisture<0?'—':s.moisture+' %')+"
"row('Used today',s.today_s+' s / '+s.runs+' runs')+"
"row('Program serial',s.serial)+row('Window closes in',s.window_left+' min')+"
"row('Uptime',s.uptime+' s');}catch(e){}}"
"function row(k,v){return '<tr><td>'+k+'</td><td>'+v+'</td></tr>'}"
"async function pump(on){await fetch('/api/pump',{method:'POST',body:JSON.stringify({on:!!on})});tick()}"
"f.onsubmit=async e=>{e.preventDefault();const b=fw.files[0];if(!b)return;"
"msg.textContent='uploading '+b.size+' bytes…';"
"const r=await fetch('/api/ota',{method:'POST',body:b});"
"msg.textContent=await r.text();};"
"tick();setInterval(tick,2000);"
"</script>";

/* ---- auth ------------------------------------------------------------------------------- */

static bool auth_ok(httpd_req_t *req)
{
    if (CONFIG_PLANT_PUMP_WEB_PASSWORD[0] == '\0') return true;     /* not configured */

    char hdr[128];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) return false;
    if (strncmp(hdr, "Basic ", 6) != 0) return false;

    unsigned char dec[128];
    size_t n = 0;
    if (mbedtls_base64_decode(dec, sizeof(dec) - 1, &n,
                              (const unsigned char *)hdr + 6, strlen(hdr) - 6) != 0) return false;
    dec[n] = '\0';

    const char *colon = strchr((char *)dec, ':');       /* user is ignored; the password is it */
    return colon && strcmp(colon + 1, CONFIG_PLANT_PUMP_WEB_PASSWORD) == 0;
}

static esp_err_t deny(httpd_req_t *req)
{
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"plant pump\"");
    return httpd_resp_sendstr(req, "authentication required");
}

/* ---- handlers --------------------------------------------------------------------------- */

static esp_err_t h_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, PAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_status(httpd_req_t *req)
{
    uint8_t age = 0xFF; pp_msrc_t src = PP_MSRC_LOCAL_ADC;
    int moist = pp_we_effective_moisture(&age, &src);

    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "{\"version\":\"%s\",\"pump\":%d,\"automation\":%d,\"engine\":%d,\"veto\":%d,"
        "\"moisture\":%d,\"moisture_age\":%u,\"today_s\":%u,\"runs\":%u,\"serial\":%lu,"
        "\"window_left\":%u,\"uptime\":%lu,\"flags\":%u}",
        plant_pump_version(), pp_pump_is_on() ? 1 : 0, pp_we_is_enabled() ? 1 : 0,
        (int)pp_we_state(), (int)pp_we_last_veto(), moist, (unsigned)age,
        (unsigned)pp_we_today_run_s(), (unsigned)pp_we_today_runs(),
        (unsigned long)pp_wp_serial(), (unsigned)pp_wifi_remaining_min(),
        (unsigned long)(esp_timer_get_time() / 1000000), (unsigned)pp_pump_status_flags());

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t h_pump(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);

    char body[64];
    int len = httpd_req_recv(req, body, sizeof(body) - 1);
    if (len <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty body");
    body[len] = '\0';

    /* Small enough that a JSON parser would cost more than it explains. */
    const bool on = strstr(body, "true") != NULL || strstr(body, ":1") != NULL;
    esp_err_t err = pp_pump_set(on);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "pump %s refused: %s", on ? "ON" : "OFF", esp_err_to_name(err));
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, esp_err_to_name(err));
    }
    return httpd_resp_sendstr(req, on ? "on" : "off");
}

static esp_err_t h_ota(httpd_req_t *req)
{
    if (!auth_ok(req)) return deny(req);

    /* Same rule as the Zigbee path: the update lands via a reboot, and a reboot with the pump
     * latched on keeps watering. Refuse rather than interrupt a cycle silently. */
    if (pp_pump_is_on()) {
        pp_event_log_add(EVT_OTA, PP_OTA_EVT_REFUSED);
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "refused: the pump is running");
    }
    if (req->content_len <= 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no image");
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no OTA slot");

    esp_ota_handle_t h = 0;
    esp_err_t err = esp_ota_begin(part, req->content_len, &h);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota_begin");

    pp_pump_inhibit(true, "web ota");
    pp_event_log_add(EVT_OTA, PP_OTA_EVT_START);
    ESP_LOGW(TAG, "OTA upload -> %s, %d bytes (pump locked)", part->label, req->content_len);

    static char chunk[OTA_CHUNK];          /* static: 2 KB does not belong on the httpd stack */
    int left = req->content_len;
    while (left > 0) {
        int got = httpd_req_recv(req, chunk, (left < OTA_CHUNK) ? left : OTA_CHUNK);
        if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (got <= 0) { err = ESP_FAIL; break; }
        err = esp_ota_write(h, chunk, got);
        if (err != ESP_OK) break;
        left -= got;
    }

    if (err == ESP_OK) err = esp_ota_end(h);
    else               esp_ota_abort(h);
    if (err == ESP_OK) err = esp_ota_set_boot_partition(part);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(err));
        pp_event_log_add(EVT_OTA, PP_OTA_EVT_ABORTED);
        pp_pump_inhibit(false, "web ota");
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, esp_err_to_name(err));
    }

    pp_event_log_add(EVT_OTA, PP_OTA_EVT_APPLYING);
    httpd_resp_sendstr(req, "written — rebooting into the new image, it must pass the health "
                            "gate or it will be rolled back");
    pp_pump_set(false);                    /* belt and braces before the reboot */
    ESP_LOGW(TAG, "OTA written — rebooting into %s", part->label);
    vTaskDelay(pdMS_TO_TICKS(400));        /* let the response actually leave */
    esp_restart();
    return ESP_OK;
}

/* ---- lifecycle -------------------------------------------------------------------------- */

esp_err_t pp_web_start(void)
{
    if (s_httpd) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    cfg.stack_size       = 6144;           /* the OTA handler does flash work */
    cfg.recv_wait_timeout = 15;            /* a 1 MB upload over a shared radio is not instant */
    cfg.send_wait_timeout = 15;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) { s_httpd = NULL; return err; }

    static const httpd_uri_t uris[] = {
        {.uri = "/",            .method = HTTP_GET,  .handler = h_root},
        {.uri = "/api/status",  .method = HTTP_GET,  .handler = h_status},
        {.uri = "/api/pump",    .method = HTTP_POST, .handler = h_pump},
        {.uri = "/api/ota",     .method = HTTP_POST, .handler = h_ota},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(s_httpd, &uris[i]);

    ESP_LOGW(TAG, "listening on :80 (%s)", CONFIG_PLANT_PUMP_WEB_PASSWORD[0]
                                            ? "password required for pump/OTA"
                                            : "NO password — set CONFIG_PLANT_PUMP_WEB_PASSWORD");
    return ESP_OK;
}

void pp_web_stop(void)
{
    if (!s_httpd) return;
    httpd_stop(s_httpd);
    s_httpd = NULL;
    ESP_LOGI(TAG, "stopped");
}

bool pp_web_running(void) { return s_httpd != NULL; }

#else  /* !CONFIG_PLANT_PUMP_ENABLE_WIFI */

esp_err_t pp_web_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void      pp_web_stop(void) { }
bool      pp_web_running(void) { return false; }

#endif
