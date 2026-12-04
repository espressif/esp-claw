set(requires claw_lua_runtime touch_button_sensor touch_sensor_lowlevel)
if(NOT IDF_TARGET STREQUAL "linux")
    # The board table and the GPIO-to-channel map exist on chips only; linux callers pass gpios explicitly.
    list(APPEND requires esp_board_manager esp_driver_touch_sens)
endif()

idf_component_register(
    SRCS
        "src/lua_driver_touch.c"
    INCLUDE_DIRS
        "src"
    REQUIRES
        ${requires}
)

idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
