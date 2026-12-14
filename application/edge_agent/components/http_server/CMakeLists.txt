set(FRONTEND_SOURCE_DIR        "${CMAKE_CURRENT_LIST_DIR}/frontend_source")
set(FRONTEND_DIST_HTML_GZ      "${FRONTEND_SOURCE_DIR}/dist/index.html.gz")
set(FRONTEND_PUBLIC_FAVICON_ICO  "${FRONTEND_SOURCE_DIR}/public/favicon.ico")

if(NOT EXISTS "${FRONTEND_DIST_HTML_GZ}")
    message(FATAL_ERROR
        "\n"
        "Frontend bundle not found: ${FRONTEND_DIST_HTML_GZ}\n"
        "Build the SolidJS UI before running idf.py build, e.g.:\n"
        "    cd ${FRONTEND_SOURCE_DIR}\n"
        "    pnpm install --frozen-lockfile\n"
        "    pnpm run build\n")
endif()

set(http_server_srcs
    "http_server_core.c"
    "http_server_assets.c"
    "http_server_config_api.c"
    "http_server_llm_api.c"
    "http_server_status_api.c"
    "http_server_files_api.c"
    "http_server_wechat_api.c"
    "http_server_webim_api.c"
    "http_server_webim_stream.c"
    "http_server_webim_sessions.c"
    "http_server_json.c"
    "http_server_utils.c"
)

set(http_server_requires
    app_config
    agent_host
    lua_module_im
    esp_http_server
    esp_http_client
    mbedtls
    claw_utils
    esp_app_format
    esp_timer
    heap
)

if(CONFIG_APP_LUA_MODULE_HTTP_SERVER)
    list(APPEND http_server_srcs "http_server_lua_app_api.c")
    list(APPEND http_server_requires lua_module_http_server)
endif()

if(CONFIG_APP_EVENT_ROUTER)
    list(APPEND http_server_srcs "http_server_automation_api.c")
    list(APPEND http_server_requires lua_module_router)
endif()

if(CONFIG_APP_SCHEDULER)
    list(APPEND http_server_requires lua_module_scheduler)
endif()

if(CONFIG_APP_PKG)
    list(APPEND http_server_srcs "http_server_skills_lab_api.c")
    list(APPEND http_server_requires lua_module_pkg)
endif()

idf_component_register(
    SRCS
        ${http_server_srcs}
    INCLUDE_DIRS
        "include"
    EMBED_FILES
        "${FRONTEND_DIST_HTML_GZ}"
        "${FRONTEND_PUBLIC_FAVICON_ICO}"
    REQUIRES
        ${http_server_requires}
)

# Rebuild the component whenever the bundled UI asset changes on disk.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FRONTEND_DIST_HTML_GZ}")

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
