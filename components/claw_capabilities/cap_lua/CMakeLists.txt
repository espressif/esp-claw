set(srcs
    "src/cap_lua.c"
)
if(CONFIG_APP_CLAW_ENABLE_CLI)
    list(APPEND srcs "src/cmd_cap_lua.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS
        "include"
        "src"
    # app_claw discovers the local registry; expose it to cap_lua users.
    REQUIRES
        claw_hw_registry
        claw_cap
        claw_lua_runtime
        claw_utils
        console
        esp_timer
        freertos
)
