idf_component_register(
    SRCS "test_http.c"
    EMBED_TXTFILES "lua/http_app.lua" "lua/http_client.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner esp_event esp_http_server esp_netif lua_module_http lua_module_http_server lua_module_json lua_module_time unity
    WHOLE_ARCHIVE
)
