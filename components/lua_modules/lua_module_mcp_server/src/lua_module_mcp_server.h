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

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the "mcp_server" Lua module on a Lua runtime
 *
 * @note The host retains ownership of service until every VM has been closed.
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] service  Borrowed claw_service_ref_handle_t pointing to claw_mcp_server_handle_t
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_mcp_server_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t service);

/**
 * @brief Module registry descriptor for "mcp_server"
 *
 *        Bind ctx to the MCP server's claw_service_ref_handle_t.
 */
extern const claw_lua_module_desc_t lua_module_mcp_server_desc;

#ifdef __cplusplus
}
#endif
