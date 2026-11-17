idf_component_register(
    SRCS "src/http_settings.c"
 "src/lua_module_http.c" "src/lua_http_client.c"
    INCLUDE_DIRS "src" REQUIRES settings claw_lua_runtime claw_utils esp_http_client mbedtls)
