# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov
#
# zignode — a modular ESP32 Zigbee/Wi-Fi node (M5Stack NanoH2 / Seeed XIAO ESP32-C6).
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
# mDNS only exists on the Wi-Fi target; keep it out of the H2 requirement list entirely.
if(IDF_TARGET STREQUAL "esp32c6")
    set(ZN_MDNS_REQ mdns)
else()
    set(ZN_MDNS_REQ "")
endif()

idf_component_register(
    SRCS
        "src/zignode.c"
        "src/zn_registry.c"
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
        "src/sys_health.c"
        "src/i2c_bus.c"
        "src/oled.c"
        "src/scroll.c"
        "src/envpro.c"
        "src/asr.c"
        "src/iaq.c"
        "src/vendor/bme68x/bme68x.c"
        "src/beeper.c"
        "src/rtc.c"
        "src/sd.c"
    # include/ is the component's PUBLIC API surface — deliberately just zignode.h for
    # now (an app needs nothing else to run the firmware; growing a public API later is
    # easy, shrinking one is a breaking change). Everything else is component-private.
    INCLUDE_DIRS      "include"
    PRIV_INCLUDE_DIRS "src/private_include"
    REQUIRES      esp_driver_gpio
    # esp_wifi/esp_netif/esp_event/esp_coex are listed unconditionally on purpose: component
    # requirements are resolved during CMake's early expansion, BEFORE Kconfig values exist, so
    # a `if(CONFIG_...)` here would silently evaluate false and drop the dependency. The Wi-Fi
    # source compiles to nothing on a build without CONFIG_ZIGNODE_ENABLE_WIFI (and the
    # option cannot even be selected on the H2, which has no SOC_WIFI_SUPPORTED).
    # mdns is a MANAGED component (moved out of IDF core) and is Wi-Fi-only, so unlike the core
    # deps above it is added per-target rather than unconditionally: IDF_TARGET *is* known during
    # early expansion (only Kconfig values are not), so this keeps the H2 build from pulling it.
    # The matching managed dependency in idf_component.yml is gated on the same target.
    PRIV_REQUIRES esp_timer nvs_flash app_update esp_adc esp_driver_rmt
                  esp_wifi esp_netif esp_event esp_coex esp_http_server mbedtls esp_driver_tsens
                  ieee802154   # esp_ieee802154_get_recent_rssi()/_lqi() for the Zigbee link panel
                  # Expansion-Base peripheral drivers (core IDF; unreferenced ones link nothing, so
                  # they cost the other boards nothing): OLED+RTC I2C, buzzer LEDC, microSD SPI+FATFS,
                  # and UART for whatever the second port (D6/D7) is carrying — the Unit ASR today.
                  esp_driver_i2c esp_driver_ledc esp_driver_spi esp_driver_sdspi sdmmc fatfs vfs
                  esp_driver_uart
                  ${ZN_MDNS_REQ}
)

# ---- The web page ships gzipped ----
# 15 KB of HTML is roughly ten TCP segments on a radio shared with 802.15.4, and a stall in the
# middle is what "the page only half loads" looks like. gzip takes it to about a quarter of
# that, which fits in one or two. Compressed at BUILD time so the device spends no cycles and
# no RAM on it, and so the source stays a normal .html file instead of escaped C literals.
set(ZN_WEB_SRC "${COMPONENT_DIR}/src/web/index.html")
set(ZN_WEB_GZ  "${CMAKE_CURRENT_BINARY_DIR}/index.html.gz")
add_custom_command(
    OUTPUT  "${ZN_WEB_GZ}"
    COMMAND ${PYTHON} -c
            "import gzip,sys; open(sys.argv[2],'wb').write(gzip.compress(open(sys.argv[1],'rb').read(),9))"
            "${ZN_WEB_SRC}" "${ZN_WEB_GZ}"
    DEPENDS "${ZN_WEB_SRC}"
    COMMENT "Compressing the web panel"
    VERBATIM)
add_custom_target(zn_web_gz DEPENDS "${ZN_WEB_GZ}")
add_dependencies(${COMPONENT_LIB} zn_web_gz)
target_add_binary_data(${COMPONENT_LIB} "${ZN_WEB_GZ}" BINARY)

# Bosch's API defaults to float maths. The ESP32-C6 has no FPU, so that would be software-emulated
# for no gain: the integer build reports temperature x100 and humidity x1000, which is exactly the
# fixed-point form Zigbee's measurement clusters use anyway.
target_compile_definitions(${COMPONENT_LIB} PRIVATE BME68X_DO_NOT_USE_FPU)
