idf_component_register(
    SRCS "src/lua_module_router.c" "src/claw_event_router.c" "src/router_execution.c" "src/router_rules.c" "src/router_template.c" "src/router_compiled.c" "src/claw_event_router_console.c"
    INCLUDE_DIRS "src"
    REQUIRES claw_lua_runtime claw_utils freertos
    PRIV_REQUIRES console
)
