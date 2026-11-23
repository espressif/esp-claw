/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_service_ref.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_mcp_server.h"
// The host retains service ownership until every VM has been closed.
esp_err_t lua_module_mcp_server_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t service);
// Bind ctx to the MCP server's claw_service_ref_handle_t.
extern const claw_lua_module_desc_t lua_module_mcp_server_desc;
