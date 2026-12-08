idf_component_register(
    SRCS "test_http.c" "mock_http_client.c"
    EMBED_TXTFILES "lua/http_contract.lua"
                   "../../../../lua_module_skill/skills/skills_lab_downloader/scripts/download_package.lua"
    PRIV_REQUIRES claw_test_lua claw_test_runner claw_utils esp_http_client esp_timer
                  lua_module_http lua_module_json lua_module_runtime lua_module_storage unity
    WHOLE_ARCHIVE
)

set(wrapped_symbols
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
    esp_timer_get_time
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
