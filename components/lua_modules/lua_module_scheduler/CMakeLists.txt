idf_component_register(
    SRCS "src/scheduler_settings.c"

     "src/lua_module_scheduler.c" "src/claw_scheduler.c" "src/claw_scheduler_parser.c" "src/claw_scheduler_store.c" "src/claw_scheduler_service.c" "src/claw_scheduler_console.c"
    INCLUDE_DIRS "src"
    REQUIRES settings claw_lua_runtime claw_utils nvs_flash
    PRIV_REQUIRES esp_timer console
)
