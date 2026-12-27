/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "http_settings.h"
#include "claw_lua_module.h"
#include "mcp_mdns.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Lua MCP client module handle
 *
 *        Holds the host-configured HTTP host allowlist (copied and not exposed to Lua) and
 *        borrowed mDNS discovery handle. Owned by the Lua runtime once registered.
 */
typedef struct lua_mcp_client_module_t *lua_mcp_client_module_handle_t;

/**
 * @brief Update the HTTP host allowlist enforced for outbound MCP requests
 *
 *        The allowlist CSV string is copied under the module mutex and is not exposed to Lua.
 *
 * @param[in] module     MCP module handle returned by lua_module_mcp_client_register()
 * @param[in] allowlist  Comma-separated host allowlist string fitting in the HTTP settings buffer
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  module or allowlist is NULL, or allowlist exceeds buffer capacity
 */
esp_err_t lua_module_mcp_client_configure(lua_mcp_client_module_handle_t module, const char *allowlist);

/**
 * @brief Register the "mcp_client" Lua module on a Lua runtime
 *
 *        The runtime owns the created module and frees it on shutdown; discovery is borrowed until
 *        all VMs are closed.
 *
 * @param[in]  runtime        Lua runtime handle
 * @param[in]  allowlist_csv  Initial comma-separated HTTP host allowlist string (copied)
 * @param[in]  discovery      Borrowed mDNS discovery handle
 * @param[out] out            Borrowed MCP module handle for runtime reconfiguration, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  out, allowlist_csv, or discovery is NULL
 *       - ESP_ERR_NO_MEM       Out of memory, mutex creation failed, or initial allowlist exceeded buffer capacity
 *       - Others               Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_mcp_client_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv, mcp_mdns_handle_t discovery, lua_mcp_client_module_handle_t *out);

#ifdef __cplusplus
}
#endif
