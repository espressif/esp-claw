idf_component_register(SRCS "src/lua_module_http.c" "src/lua_http_client.c"
    INCLUDE_DIRS "src" REQUIRES claw_lua_runtime claw_utils esp_http_client mbedtls)
