idf_component_register(
    SRCS "src/time_sync_settings.c" "src/time_settings.c"
        "src/lua_module_system.c"
        "src/system_services.c"
        "src/claw_time_sync.c"
        "src/claw_time_sync_service.c"
        "src/system_info.c"
    INCLUDE_DIRS
        "src"
    REQUIRES settings
        claw_lua_runtime
        claw_utils
        esp_app_format
        esp_netif
        esp_timer
        esp_wifi
        freertos
        heap
)
