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
        "src/watering_program.c"
        "src/watering_engine.c"
        "src/board.c"
        "src/pump_control.c"
        "src/moisture.c"
        "src/status_led.c"
        "src/button.c"
        "src/nvs_store.c"
        "src/zigbee_device.c"
        "src/ir_blaster.c"
        "src/event_log.c"
        "src/ota_guard.c"
        "src/wifi_window.c"
        "src/web_ui.c"
        "src/time_source.c"
    # include/ is the component's PUBLIC API surface — deliberately just plant_pump.h for
    # now (an app needs nothing else to run the firmware; growing a public API later is
    # easy, shrinking one is a breaking change). Everything else is component-private.
    INCLUDE_DIRS      "include"
    PRIV_INCLUDE_DIRS "src/private_include"
    REQUIRES      esp_driver_gpio
    # esp_wifi/esp_netif/esp_event/esp_coex are listed unconditionally on purpose: component
    # requirements are resolved during CMake's early expansion, BEFORE Kconfig values exist, so
    # a `if(CONFIG_...)` here would silently evaluate false and drop the dependency. The Wi-Fi
    # source compiles to nothing on a build without CONFIG_PLANT_PUMP_ENABLE_WIFI (and the
    # option cannot even be selected on the H2, which has no SOC_WIFI_SUPPORTED).
    PRIV_REQUIRES esp_timer nvs_flash app_update esp_adc esp_driver_rmt
                  esp_wifi esp_netif esp_event esp_coex esp_http_server mbedtls
)
