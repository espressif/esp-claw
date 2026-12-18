set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../../..")
set(HTTP_SERVER_DIR "${CMAKE_CURRENT_LIST_DIR}/../../..")

if(NOT CMAKE_SCRIPT_MODE_FILE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${HTTP_SERVER_DIR}/http_server_webim_stream.c")
    file(READ "${HTTP_SERVER_DIR}/http_server_webim_stream.c" WEBIM_SRC)
    string(REPLACE "\"http_server_priv.h\"" "\"webim_stream_stubs.h\"" WEBIM_SRC "${WEBIM_SRC}")
    string(REPLACE "#include \"esp_timer.h\"" "/* stubbed by webim_stream_stubs.h */" WEBIM_SRC "${WEBIM_SRC}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/http_server_webim_stream_test.c" "${WEBIM_SRC}")
endif()

idf_component_register(
    SRCS "test_json.c" "test_llm.c" "test_files.c"
         "test_webim_stream.c"
         "${HTTP_SERVER_DIR}/http_server_json.c"
         "${HTTP_SERVER_DIR}/http_server_utils.c"
    PRIV_INCLUDE_DIRS "stub_include"
                      "."
                      "${CMAKE_CURRENT_BINARY_DIR}"
                      "${HTTP_SERVER_DIR}"
                      "${HTTP_SERVER_DIR}/include"
                      "${REPO_ROOT}/application/edge_agent/components/app_config/include"
                      "${REPO_ROOT}/agent-framework/crates/claw-cabi/include"
                      "${REPO_ROOT}/components/runtime/agent_host/include"
                      "${REPO_ROOT}/components/foundation/claw_hw_registry/include"
                      "${REPO_ROOT}/components/lua_modules/lua_module_http/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_im/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_mcp_server/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_scheduler/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_time/src/service"
                      "${REPO_ROOT}/components/lua_modules/lua_module_web_search/src"
                      "${REPO_ROOT}/components/network/wifi_manager/include"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner claw_utils cjson settings unity esp_http_client mbedtls esp_timer
    WHOLE_ARCHIVE
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_APP_HTTP_WS_CLIENTS=2)

foreach(symbol esp_http_client_init esp_http_client_set_header esp_http_client_set_timeout_ms
               esp_http_client_open esp_http_client_fetch_headers esp_http_client_get_status_code
               esp_http_client_read esp_http_client_is_complete_data_received esp_http_client_cleanup)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
