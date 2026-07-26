/*
 * ota_guard.h — decides whether a freshly installed image gets to keep running.
 *
 * With CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE the bootloader starts a new OTA image in
 * ESP_OTA_IMG_PENDING_VERIFY. If the image never confirms itself, the next reboot reverts to
 * the slot it came from. That is the whole anti-brick mechanism, and it is only worth
 * anything if the confirmation means something: calling
 * esp_ota_mark_app_valid_cancel_rollback() at the end of init confirms an image that reached
 * the end of init, which a broken image usually does.
 *
 * So the gate waits for evidence instead:
 *   - the pump is parked (a stuck-on pump is the failure that actually matters here),
 *   - Zigbee has joined, so the image can still be reached to push a fix,
 *   - and it has stayed that way for CONFIG_PLANT_PUMP_OTA_CONFIRM_DELAY_S.
 *
 * With a fallback: if the coordinator is simply switched off, a good image would be rolled
 * back for a reason that has nothing to do with the image, so after
 * CONFIG_PLANT_PUMP_OTA_CONFIRM_FALLBACK_S it confirms anyway and says so in the event log.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
#pragma once

#include "esp_err.h"

/* Start the gate. A no-op (returns ESP_OK) when the running image is not pending verify,
 * which is the normal case for a serial-flashed build. Safe to call when OTA is disabled. */
esp_err_t pp_ota_guard_start(void);
