set(bm_requires claw_lua_runtime)
if(NOT IDF_TARGET STREQUAL "linux")
    list(APPEND bm_requires espressif__esp_board_manager)
endif()

idf_component_register(
    SRC_DIRS
        "src"
    INCLUDE_DIRS
        "src"
    REQUIRES
        ${bm_requires}
)
