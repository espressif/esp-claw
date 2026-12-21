idf_component_register(
    SRCS "test_image_gen.c" "mock_http_client.c"
    PRIV_REQUIRES claw_test_lua claw_test_runner cjson esp_http_client lua_module_image_gen unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    esp_http_client_init
    esp_http_client_cleanup
    esp_http_client_close
    esp_http_client_set_timeout_ms
    esp_http_client_set_method
    esp_http_client_set_header
    esp_http_client_open
    esp_http_client_write
    esp_http_client_fetch_headers
    esp_http_client_get_status_code
    esp_http_client_read
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
