idf_component_register(
    SRCS
        "app_config.c"
        "app_config_catalog.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        settings
        wifi_manager
        lua_module_time
    PRIV_REQUIRES
        agent_host
        audio_hub
        display_service
        lua_module_im
        lua_module_web_search
        lua_module_image_gen
        lua_module_http
        lua_module_scheduler
        lua_module_mcp_server
        lua_module_pkg
        claw_utils
        esp_timer
        freertos
)

# Keep headless builds independent of the display stack.
if(CONFIG_APP_SYSTEM_UI_ENABLE)
    idf_component_optional_requires(PRIVATE system_ui)
endif()
