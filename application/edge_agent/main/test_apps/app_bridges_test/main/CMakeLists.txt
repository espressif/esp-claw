set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../..")
set(COMPONENTS_DIR "${REPO_ROOT}/components")

idf_component_register(
    SRCS "test_app_bridges.c"
         "../../../app_bridges.c"
         "${COMPONENTS_DIR}/runtime/agent_host/src/agent_host_router_event.c"
    PRIV_INCLUDE_DIRS "stub_include"
                      "../../.."
                      "${REPO_ROOT}/agent-framework/crates/claw-cabi/include"
                      "${COMPONENTS_DIR}/foundation/claw_hw_registry/include"
                      "${COMPONENTS_DIR}/foundation/claw_utils/include"
                      "${COMPONENTS_DIR}/foundation/settings/include"
                      "${COMPONENTS_DIR}/lua_modules/lua_module_app/src"
                      "${COMPONENTS_DIR}/lua_modules/lua_module_im/src"
                      "${COMPONENTS_DIR}/lua_modules/lua_module_router/src"
                      "${COMPONENTS_DIR}/lua_modules/lua_module_scheduler/src"
                      "${COMPONENTS_DIR}/network/mcp_mdns/include"
                      "${COMPONENTS_DIR}/network/wifi_manager/include"
                      "${COMPONENTS_DIR}/runtime/agent_host/include"
                      "${COMPONENTS_DIR}/runtime/agent_host/src"
                      "${COMPONENTS_DIR}/runtime/app_registry/include"
                      "${COMPONENTS_DIR}/runtime/claw_lua_runtime/include"
    PRIV_REQUIRES claw_test_runner cjson esp_timer espressif__lua unity
    WHOLE_ARCHIVE
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE CONFIG_APP_SCHEDULER=1)

target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_timer_get_time")
