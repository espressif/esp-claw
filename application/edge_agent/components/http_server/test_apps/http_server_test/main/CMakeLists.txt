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
    SRCS "test_json.c"
         "test_webim_stream.c"
         "${HTTP_SERVER_DIR}/http_server_json.c"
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
    PRIV_REQUIRES claw_lua_runtime claw_test_runner claw_utils cjson settings unity
    WHOLE_ARCHIVE
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_APP_HTTP_WS_CLIENTS=2)
