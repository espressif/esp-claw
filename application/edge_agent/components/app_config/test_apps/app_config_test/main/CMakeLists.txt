set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../../../..")

idf_component_register(
    SRCS "test_settings.c"
         "mock_nvs.c"
         "mock_task.c"
         "../../../app_config.c"
         "../../../app_config_catalog.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_http/src/http_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_im/src/feishu_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_im/src/qq_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_im/src/telegram_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_im/src/wechat_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_mcp_server/src/mcp_server_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_pkg/src/settings/skills_lab_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_scheduler/src/scheduler_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_time/src/service/time_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_time/src/service/time_sync_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_web_search/src/web_search_settings.c"
         "${REPO_ROOT}/components/lua_modules/lua_module_image_gen/src/image_gen_settings.c"
         "${REPO_ROOT}/components/media/audio_hub/src/audio_settings.c"
         "${REPO_ROOT}/components/media/display_service/src/display_settings.c"
         "${REPO_ROOT}/components/network/wifi_manager/wifi_settings.c"
         "${REPO_ROOT}/components/runtime/agent_host/src/llm_settings.c"
    PRIV_INCLUDE_DIRS "../../../include"
                      "${REPO_ROOT}/agent-framework/crates/claw-cabi/include"
                      "${REPO_ROOT}/components/lua_modules/lua_module_http/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_im/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_mcp_server/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_pkg/src/settings"
                      "${REPO_ROOT}/components/lua_modules/lua_module_scheduler/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_time/src/service"
                      "${REPO_ROOT}/components/lua_modules/lua_module_web_search/src"
                      "${REPO_ROOT}/components/lua_modules/lua_module_image_gen/src"
                      "${REPO_ROOT}/components/media/audio_hub/include"
                      "${REPO_ROOT}/components/media/display_service/include"
                      "${REPO_ROOT}/components/network/wifi_manager/include"
                      "${REPO_ROOT}/components/runtime/agent_host/include"
    PRIV_REQUIRES claw_lua_runtime claw_test_runner claw_utils cjson nvs_flash settings unity
    WHOLE_ARCHIVE
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    CONFIG_LLM_TRIAL_ENABLE=1
    CONFIG_APP_WIFI_SSID=""
    CONFIG_APP_WIFI_PASSWORD=""
    CONFIG_APP_SEARCH_HTTP_ALLOWLIST="*"
    CONFIG_APP_IM_TG=1
    CONFIG_APP_IM_QQ=1
    CONFIG_APP_IM_FEISHU=1
    CONFIG_APP_IM_WECHAT=1
    CONFIG_APP_LUA_MODULE_WEB_SEARCH=1
    CONFIG_APP_LUA_MODULE_IMAGE_GEN=1
    CONFIG_APP_LUA_MODULE_HTTP=1
    CONFIG_APP_SCHEDULER=1
    CONFIG_APP_TIME_SYNC=1
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-parameter)

set(wrapped_symbols
    nvs_open
    nvs_close
    nvs_get_str
    nvs_get_blob
    nvs_set_str
    nvs_set_blob
    nvs_erase_key
    nvs_commit
    claw_task_create
    claw_task_delete
    esp_err_to_name
)
foreach(symbol ${wrapped_symbols})
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${symbol}")
endforeach()
