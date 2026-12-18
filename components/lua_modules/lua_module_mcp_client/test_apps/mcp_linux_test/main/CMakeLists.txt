idf_component_register(
    SRCS "host_mcp_network.c"
         "test_mcp.c"
         "../../../../../network/mcp_protocol/src/mcp_protocol.c"
         "../../../src/lua_module_mcp_client.c"
         "../../../src/mcp_transport.c"
    PRIV_INCLUDE_DIRS "."
                      "../../../src"
                      "../../../../lua_module_http/src"
                      "../../../../../network/mcp_protocol/include"
                      "../../../../../network/mcp_mdns/include"
    PRIV_REQUIRES claw_test_runner claw_lua_runtime claw_utils cjson
                  esp_http_client espressif__mcp-c-sdk freertos mbedtls settings unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    claw_paths_get
    esp_fill_random
    esp_http_client_init
    esp_http_client_cleanup
    esp_http_client_close
    esp_http_client_set_timeout_ms
    esp_http_client_set_post_field
    esp_http_client_set_header
    esp_http_client_get_status_code
    esp_http_client_perform
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
