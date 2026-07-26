# SPDX-License-Identifier: MIT
# The application is just the entry point; all firmware logic lives in the
# components/plant_pump component.
idf_component_register(
    SRCS "app_main.c"
    INCLUDE_DIRS "."
    REQUIRES plant_pump
)
