# SPDX-License-Identifier: MIT
idf_component_register(
    SRCS
        "app_main.c"
        "board.c"
        "pump_control.c"
        "moisture.c"
        "scheduler.c"
        "status_led.c"
        "button.c"
        "nvs_store.c"
        "zigbee_device.c"
        "ir_blaster.c"
        "event_log.c"
    INCLUDE_DIRS "."
)
