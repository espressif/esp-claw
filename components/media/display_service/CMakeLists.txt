if(IDF_TARGET STREQUAL "linux")
    # No panel on linux: the headless service shared with the web simulator drives a virtual display.
    idf_component_register(
        SRCS
            "headless/display_service_headless.c"
            "headless/display_service_port_linux.c"
        INCLUDE_DIRS
            "include"
        PRIV_INCLUDE_DIRS
            "headless"
        REQUIRES
            lvgl
        PRIV_REQUIRES
            esp_timer
    )
    return()
endif()

idf_component_register(
    SRCS
        "src/display_service.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        esp_board_manager
        esp_lcd
        esp_lcd_touch
        esp_lvgl_adapter
        lvgl
)
