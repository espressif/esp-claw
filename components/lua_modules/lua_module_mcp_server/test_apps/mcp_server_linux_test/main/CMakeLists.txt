idf_component_register(
    SRCS "host_server.c"
         "test_apps.c"
         "test_server.c"
         "../../../../../network/mcp_protocol/src/mcp_protocol.c"
         "../../../../../network/mcp_mdns/src/mcp_mdns.c"
         "../../../src/claw_mcp_server.c"
         "../../../src/claw_mcp_service.c"
         "../../../src/lua_module_mcp_server.c"
         "../../../src/mcp_server_apps.c"
         "../../../src/mcp_server_app_workspace.c"
         "../../../src/mcp_server_development.c"
         "../../../src/mcp_server_http.c"
         "../../../src/mcp_server_reference.c"
         "../../../src/mcp_server_settings.c"
         "../../../src/mcp_server_tools.c"
    PRIV_INCLUDE_DIRS "stub_include"
                      "."
                      "../../../src"
                      "../../../../../network/mcp_protocol/include"
                      "../../../../../network/mcp_mdns/include"
    PRIV_REQUIRES app_registry claw_test_runner claw_lua_runtime claw_utils cjson
                  esp_app_format esp_netif esp_timer espressif__mcp-c-sdk freertos
                  lua_module_app lua_module_runtime lua_module_thread mbedtls settings unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    claw_paths_get
    esp_timer_get_time
    esp_fill_random
    rename
    httpd_start
    httpd_stop
    httpd_register_uri_handler
    httpd_unregister_uri
    httpd_req_to_sockfd
    httpd_req_get_hdr_value_len
    httpd_req_get_hdr_value_str
    httpd_req_recv
    httpd_resp_set_status
    httpd_resp_set_type
    httpd_resp_set_hdr
    httpd_resp_send
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
# Sources are compiled directly into main without loading the component Kconfig.
target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT=1)
