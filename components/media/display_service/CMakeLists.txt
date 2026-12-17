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

set(display_service_sources "src/display_service.c")
set(display_service_private_deps)
if(DEFINED CONFIG_DISPLAY_SERVICE_RAW_TE_GPIO AND CONFIG_DISPLAY_SERVICE_RAW_TE_GPIO GREATER_EQUAL 0)
    list(APPEND display_service_sources "src/display_service_raw_te.c")
endif()
if(IDF_TARGET MATCHES "^(esp32|esp32s2|esp32s3|esp32c5|esp32c6|esp32p4|esp32s31)$")
    list(APPEND display_service_private_deps esp_driver_gpio esp_driver_pcnt esp_timer)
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
    PRIV_REQUIRES
        ${display_service_private_deps}
)

# ILI9341 2.1.0 discards TX errors, leaving synchronous draws waiting for a missing ISR.
# Compile a corrected copy; registry sources remain untouched.
function(display_service_fix_ili9341_tx_error)
    if(NOT TARGET idf::espressif__esp_lcd_ili9341)
        return()
    endif()
    idf_component_get_property(panel_dir espressif__esp_lcd_ili9341 COMPONENT_DIR)
    idf_component_get_property(panel_lib espressif__esp_lcd_ili9341 COMPONENT_LIB)
    set(source "${panel_dir}/esp_lcd_ili9341.c")
    file(READ "${source}" original)
    string(REPLACE "    esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len);"
           "    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, \"io tx color failed\");"
           corrected "${original}")
    if(corrected STREQUAL original)
        return()
    endif()
    set(patched "${CMAKE_BINARY_DIR}/display_service_patch/esp_lcd_ili9341.c")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/display_service_patch")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    set(write_patch TRUE)
    if(EXISTS "${patched}")
        file(READ "${patched}" existing_patch)
        if(existing_patch STREQUAL corrected)
            set(write_patch FALSE)
        endif()
    endif()
    if(write_patch)
        file(WRITE "${patched}" "${corrected}")
    endif()
    get_target_property(sources ${panel_lib} SOURCES)
    list(REMOVE_ITEM sources "${source}" "esp_lcd_ili9341.c")
    set_property(TARGET ${panel_lib} PROPERTY SOURCES "${sources};${patched}")
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL display_service_fix_ili9341_tx_error)
