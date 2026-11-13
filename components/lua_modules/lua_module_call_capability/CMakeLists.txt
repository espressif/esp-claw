idf_component_register(
    SRCS
        "src/lua_module_capability.c"
    INCLUDE_DIRS
        "src"
    REQUIRES claw_cap
        claw_lua_runtime
        claw_cap
)
