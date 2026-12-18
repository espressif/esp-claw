/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_mcp_server.h"
#include "claw_service_ref.h"
#include "mcp_server_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Settings-driven MCP script server owner behind a stable borrowed reference
 *
 *        Scripts register exports and start the listener through the reference. Disabling keeps
 *        registered exports; re-enabling resumes a listener that was running when disabled.
 *        Lifecycle calls (apply_settings, start, stop, delete) must be serialized by the owner.
 */
typedef struct claw_mcp_service_t *claw_mcp_service_handle_t;

/**
 * @brief Configuration for the MCP service wrapper (alias of claw_mcp_server_config_t)
 */
typedef claw_mcp_server_config_t claw_mcp_service_config_t;

/**
 * @brief Create an MCP service wrapper and its borrowed service reference
 *
 * @param[in]  config      Service configuration, copied by the object
 * @param[out] ret_handle  Created service handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, config->runtime, or ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_service_ref_create()
 */
esp_err_t claw_mcp_service_create(const claw_mcp_service_config_t *config, claw_mcp_service_handle_t *ret_handle);

/**
 * @brief Apply MCP server enable/disable settings live
 *
 *        Enabling lazily creates the server, resumes or auto-starts it if applicable, and publishes
 *        it through the service reference. Disabling drains borrowers (up to 5 s), stops the server,
 *        and clears the reference while preserving registered script exports.
 *
 * @param[in] handle    MCP service handle
 * @param[in] settings  MCP server settings struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or settings is NULL
 *       - Others               Error from claw_mcp_server_*() or claw_service_ref_*()
 */
esp_err_t claw_mcp_service_apply_settings(claw_mcp_service_handle_t handle, const mcp_server_settings_t *settings);

/**
 * @brief Get the stable borrowed service reference exported to Lua and callers
 *
 * @param[in] handle  MCP service handle, may be NULL
 *
 * @return Borrowed service reference handle, or NULL if handle is NULL
 */
claw_service_ref_handle_t claw_mcp_service_get_ref(claw_mcp_service_handle_t handle);

/**
 * @brief Mark the Lua runtime ready and auto-start the listener if development mode is enabled
 *
 *        With development_enabled set, an enabled listener starts immediately and on subsequent re-enables.
 *
 * @param[in] handle  MCP service handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from claw_mcp_server_start()
 */
esp_err_t claw_mcp_service_start(claw_mcp_service_handle_t handle);

/**
 * @brief Drain reference borrowers within timeout_ms and stop the MCP listener
 *
 *        The service reference itself remains valid (pointing to NULL) until claw_mcp_service_delete().
 *
 * @param[in] handle      MCP service handle
 * @param[in] timeout_ms  Maximum wait time to quiesce borrowers, in milliseconds
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from claw_service_ref_quiesce(), claw_mcp_server_stop(), or claw_service_ref_set()
 */
esp_err_t claw_mcp_service_stop(claw_mcp_service_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete the MCP service, underlying server, and service reference
 *
 *        Failure retains the handle and any undeleted sub-objects for retry.
 *
 * @note Requires claw_mcp_service_stop() and every reference borrower to be gone before calling.
 *
 * @param[in] handle  MCP service handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from claw_mcp_server_delete() or claw_service_ref_delete()
 */
esp_err_t claw_mcp_service_delete(claw_mcp_service_handle_t handle);

#ifdef __cplusplus
}
#endif
