#pragma once
#include "claw_service_ref.h"
#include "claw_lua_runtime.h"
#include "claw_app_service.h"
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
#include "mcp_mdns.h"
mcp_mdns_handle_t app_mcp_discovery_get(void);
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
#include "claw_mcp_server.h"
claw_service_ref_handle_t app_mcp_server_ref_get(void);
#endif
esp_err_t app_mcp_create(claw_lua_runtime_handle_t runtime, claw_app_service_handle_t apps, bool server_enabled);
esp_err_t app_mcp_start(void);
esp_err_t app_mcp_stop(void);
esp_err_t app_mcp_delete(void);

esp_err_t app_mcp_configure(bool enabled);
