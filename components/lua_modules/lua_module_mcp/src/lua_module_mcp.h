/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "http_settings.h"
#include "claw_lua_module.h"
#include "mcp_mdns.h"
// Host HTTP allowlist is copied; it is not exposed to Lua.
typedef struct lua_mcp_module_t *lua_mcp_module_handle_t;
esp_err_t lua_module_mcp_configure(lua_mcp_module_handle_t module, const char *allowlist);
esp_err_t lua_module_mcp_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv, mcp_mdns_handle_t discovery, lua_mcp_module_handle_t *out);
