/*
 * web_ui.h — the HTTP surface that makes the Wi-Fi window worth opening.
 *
 * Runs only while the maintenance window is open (wifi_window.c starts it on GOT_IP and stops
 * it on close), so the device is not a listening service the rest of the time.
 *
 *   GET  /              a single self-contained page: status, pump control, firmware upload
 *   GET  /api/status    JSON snapshot of everything the page shows
 *   POST /api/pump      {"on":true|false}
 *   POST /api/ota       raw firmware image in the body -> OTA, then reboot
 *
 * The OTA endpoint exists because Zigbee OTA measured 16-100 B/s on a real network — hours for
 * a 600 KB image (docs/OTA.md). Over HTTP the same image takes seconds. It obeys the same
 * safety rules as the Zigbee path: refused while the pump is running, the pump is locked for
 * the duration, and the new image still has to pass the health gate or get rolled back.
 *
 * Auth is optional and off unless CONFIG_PLANT_PUMP_WEB_PASSWORD is set, in which case the
 * mutating endpoints require HTTP Basic. On a home LAN behind a window that closes itself
 * that is a defensible default; the log says loudly which one is in force.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

esp_err_t pp_web_start(void);
void      pp_web_stop(void);
bool      pp_web_running(void);

/* Whether the server comes up on its own when Wi-Fi connects. Persisted in NVS and ON by
 * default — a panel you have to remember to switch on is a panel you cannot reach when you
 * need it. Turning it off leaves Wi-Fi up (so the device is still pingable and can still be
 * reached over Zigbee) but nothing listens on port 80 until you ask for it again. */
bool      pp_web_autostart(void);
esp_err_t pp_web_set_autostart(bool on);
