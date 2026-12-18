idf_component_register(
    SRCS "mcp_http_fake.c" "test_mcp.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES claw_lua_runtime claw_test_runner cjson esp_http_client lua_module_mcp_client mcp_mdns unity
    WHOLE_ARCHIVE
)

# The fake MCP server replaces the network; the production transport and SDK stay intact.
set(fake_symbols esp_http_client_init esp_http_client_cleanup esp_http_client_close esp_http_client_set_timeout_ms
    esp_http_client_set_post_field esp_http_client_set_header esp_http_client_get_status_code esp_http_client_perform
    mcp_mdns_query_devices)
foreach(symbol ${fake_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
