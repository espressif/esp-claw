idf_component_register(SRCS "src/lua_module_app.c" "src/claw_app_service.c" INCLUDE_DIRS "src" REQUIRES claw_lua_runtime app_registry esp_timer)
