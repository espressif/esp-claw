#pragma once
#include "claw_lua_module.h"
#include "mcp_mdns.h"
// Host HTTP allowlist is copied; it is not exposed to Lua.
esp_err_t lua_module_mcp_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv, mcp_mdns_handle_t discovery);
