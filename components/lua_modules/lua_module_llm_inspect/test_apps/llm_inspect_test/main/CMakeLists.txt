idf_component_register(
    SRCS "test_providers.c" "mock_http_client.c"
    PRIV_REQUIRES claw_test_lua claw_test_runner cjson esp_http_client lua_module_llm_inspect unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
    llm_inspect_media_load
    llm_inspect_http_post_json
    esp_http_client_init
    esp_http_client_cleanup
    esp_http_client_close
    esp_http_client_set_timeout_ms
    esp_http_client_set_url
    esp_http_client_set_method
    esp_http_client_set_post_field
    esp_http_client_set_header
    esp_http_client_get_status_code
    esp_http_client_perform
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
