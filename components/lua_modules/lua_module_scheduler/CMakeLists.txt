idf_component_register(
    SRCS "src/lua_module_scheduler.c" "src/claw_scheduler.c" "src/claw_scheduler_parser.c" "src/claw_scheduler_store.c"
    INCLUDE_DIRS "src"
    REQUIRES claw_lua_runtime claw_utils nvs_flash
)
