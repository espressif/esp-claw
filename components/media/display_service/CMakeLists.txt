if(IDF_TARGET STREQUAL "linux")
    # No panel on linux: the headless service shared with the web simulator drives a virtual display.
    idf_component_register(
        SRCS
            "headless/display_service_headless.c"
            "headless/display_service_port_linux.c"
            "src/display_service_input.c"
            "src/display_settings.c"
        INCLUDE_DIRS
            "include"
        PRIV_INCLUDE_DIRS
            "headless"
            "src"
        REQUIRES
            lvgl
            settings
        PRIV_REQUIRES
            esp_timer
    )
    return()
endif()

set(display_service_sources
    "src/display_service.c"
    "src/display_service_backlight.c"
    "src/display_service_input.c"
    "src/display_settings.c"
)
set(display_service_private_deps)
if(CONFIG_DISPLAY_SERVICE_RAW_TE_SYNC)
    list(APPEND display_service_sources "src/display_service_raw_te.c")
endif()
if(IDF_TARGET MATCHES "^(esp32|esp32s2|esp32s3|esp32c5|esp32c6|esp32h2|esp32p4|esp32s31)$")
    list(APPEND display_service_private_deps esp_driver_gpio esp_driver_ledc esp_driver_pcnt esp_timer)
endif()

idf_component_register(
    SRCS
        ${display_service_sources}
    INCLUDE_DIRS
        "include"
    REQUIRES
        esp_board_manager
        esp_lcd
        esp_lcd_touch
        esp_lvgl_adapter
        lvgl
        settings
    PRIV_REQUIRES
        ${display_service_private_deps}
)

# Temporary build-time workarounds for upstream display dependencies.
include("${CMAKE_CURRENT_LIST_DIR}/cmake/patch_ili9341_tx_error.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/patch_spi_lcd_tx_chunk.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/cmake/patch_lvgl_adapter_te_lock.cmake")
