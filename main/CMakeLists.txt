# SPDX-License-Identifier: MIT
# The application is just the entry point; all firmware logic lives in the
# components/plant_pump component.
idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    # app_update: app_main.c still calls esp_ota_mark_app_valid_cancel_rollback() directly.
    # That call moves inside the component (into its health gate) in a later step, after
    # which this requirement can go away.
    REQUIRES plant_pump app_update
)
