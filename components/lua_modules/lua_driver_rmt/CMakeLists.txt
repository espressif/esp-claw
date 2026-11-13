idf_component_register(
    SRCS
        "src/lua_driver_rmt.c"
    INCLUDE_DIRS
        "src"
    REQUIRES
        claw_lua_runtime
        esp_driver_rmt
)

