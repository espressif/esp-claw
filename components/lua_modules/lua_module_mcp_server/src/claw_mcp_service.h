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
 * @brief  Settings-driven MCP script server owner behind a stable borrowed reference
 *
 *         Scripts register exports and start the listener through the reference. Disabling keeps
 *         registered exports; re-enabling resumes a listener that was running when disabled.
 *         Lifecycle calls (apply_settings/stop/delete) must be serialized by the owner.
 */
typedef struct claw_mcp_service_t *claw_mcp_service_handle_t;

typedef claw_mcp_server_config_t claw_mcp_service_config_t;

esp_err_t claw_mcp_service_create(const claw_mcp_service_config_t *config, claw_mcp_service_handle_t *ret_handle);

esp_err_t claw_mcp_service_apply_settings(claw_mcp_service_handle_t handle, const mcp_server_settings_t *settings);

claw_service_ref_handle_t claw_mcp_service_get_ref(claw_mcp_service_handle_t handle);

/**
 * @brief  Mark the Lua runtime ready; with development_enabled the enabled listener starts now and after re-enabling
 */
esp_err_t claw_mcp_service_start(claw_mcp_service_handle_t handle);

/**
 * @brief  Drain borrowers within timeout_ms and stop the listener; the reference stays valid until delete
 */
esp_err_t claw_mcp_service_stop(claw_mcp_service_handle_t handle, uint32_t timeout_ms);

/**
 * @brief  Requires stop and every reference borrower to be gone; failure retains the handle
 */
esp_err_t claw_mcp_service_delete(claw_mcp_service_handle_t handle);

#ifdef __cplusplus
}
#endif
