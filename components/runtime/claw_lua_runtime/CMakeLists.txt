idf_component_register(
    SRCS
        "src/claw_lua_value.c"
        "src/claw_lua_buffer.c"
        "src/claw_lua_development.c"
        "src/claw_lua_vm.c"
        "src/claw_lua_stdlib.c"
        "src/claw_lua_ipc.c"
        "src/claw_lua_wait.c"
        "src/claw_lua_event_queue.c"
        "src/claw_lua_hw.c"
        "src/claw_lua_runtime.c"
        "src/claw_lua_result.c"
        "src/claw_lua_module_registry.c"
        "src/claw_lua_console.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__lua claw_utils claw_hw_registry espressif__cjson pthread esp_timer esp_hw_support
    PRIV_REQUIRES console
)
