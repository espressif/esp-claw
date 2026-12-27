set(mcp_server_srcs
    "src/claw_mcp_server.c"
    "src/claw_mcp_service.c"
    "src/lua_module_mcp_server.c"
    "src/mcp_server_http.c"
    "src/mcp_server_settings.c"
    "src/mcp_server_tools.c"
)

if(CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT)
    list(APPEND mcp_server_srcs
        "src/mcp_server_development.c"
        "src/mcp_server_apps.c"
        "src/mcp_server_app_workspace.c"
        "src/mcp_server_reference.c"
    )
endif()

idf_component_register(SRCS ${mcp_server_srcs} INCLUDE_DIRS "src"
    REQUIRES settings claw_utils claw_lua_runtime lua_module_app mcp_mdns mcp_protocol esp_http_server esp_app_format)
