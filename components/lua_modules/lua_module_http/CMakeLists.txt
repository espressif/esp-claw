idf_component_register(SRCS "src/lua_module_http.c" "src/lua_http_client.c" "src/lua_http_policy.c"
    INCLUDE_DIRS "src" REQUIRES claw_lua_runtime esp_http_client mbedtls)
