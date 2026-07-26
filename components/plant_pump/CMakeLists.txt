# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov
#
# plant_pump — Zigbee plant-watering pump controller (M5Stack NanoH2 / Seeed XIAO ESP32-C6).
#
# REQUIRES notes (each verified against the sources' actual #includes):
#   - esp_driver_gpio is PUBLIC: board_pins.h (a public header for now) includes driver/gpio.h.
#   - esp_timer is NOT one of ESP-IDF's "common requirements" (see esp-idf
#     tools/cmake/build.cmake: cxx newlib freertos esp_hw_support heap log soc hal esp_rom
#     esp_common esp_system), so it must be declared explicitly.
#   - app_update publicly requires esp_partition + esp_app_format, so those aren't repeated.
#   - The managed deps (esp-zigbee-lib / esp-zboss-lib / led_strip) come from
#     idf_component.yml and are auto-injected as private requirements.
#   - No WHOLE_ARCHIVE needed: the prebuilt esp_zb_api archive references
#     esp_zb_app_signal_handler as an *undefined* symbol (verified with nm), and we define it
#     in the same translation unit as zigbee_device_start(), which the app calls — so the
#     archive member is always pulled in. Keep those two together.
idf_component_register(
    SRCS
        "src/plant_pump.c"
        "src/board.c"
        "src/pump_control.c"
        "src/moisture.c"
        "src/scheduler.c"
        "src/status_led.c"
        "src/button.c"
        "src/nvs_store.c"
        "src/zigbee_device.c"
        "src/ir_blaster.c"
        "src/event_log.c"
    # include/ holds the public API (plant_pump.h). src/ is TEMPORARILY public too, until
    # the remaining headers are sorted into public/private in the next step.
    INCLUDE_DIRS  "include" "src"
    REQUIRES      esp_driver_gpio
    PRIV_REQUIRES esp_timer nvs_flash app_update esp_adc esp_driver_rmt
)
