/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Host-owned MCP service: exports are copied script descriptions, never Lua closures.
#pragma once
#include "claw_lua_runtime.h"
#include "mcp_mdns.h"
#include "claw_app_service.h"
#define CLAW_MCP_MAX_PROPERTIES 6
#define CLAW_MCP_MAX_TOOLS 16
#define CLAW_MCP_MAX_NAME 64
#define CLAW_MCP_MAX_DESCRIPTION 512
#define CLAW_MCP_MAX_TIMEOUT_MS 120000
typedef struct claw_mcp_server_t *claw_mcp_server_handle_t;
typedef struct {
    claw_lua_runtime_handle_t runtime; // Borrowed until all requests have stopped.
    claw_app_service_handle_t apps;    // Borrowed shared App lifecycle; optional for script-only hosts.
    mcp_mdns_handle_t discovery;       // Borrowed immutable host identity/ports.
    bool development_enabled;         // Explicit host opt-in to file upload and job tools.
    bool http_stack_in_psram;         // Host guarantees external stacks and cache-safe flash writes.
} claw_mcp_server_config_t;
typedef struct {
    const char *name;
    const char *description;
    const char *path;
    const char *properties[CLAW_MCP_MAX_PROPERTIES];
    size_t property_count;
    uint32_t timeout_ms;
} claw_mcp_script_config_t;
esp_err_t claw_mcp_server_create(const claw_mcp_server_config_t *config, claw_mcp_server_handle_t *out);
// All strings are copied. Registration is allowed only while stopped; names are unique.
esp_err_t claw_mcp_server_register_script(claw_mcp_server_handle_t handle, const claw_mcp_script_config_t *config);
esp_err_t claw_mcp_server_start(claw_mcp_server_handle_t handle);
// Stops HTTP and cancels all session-owned jobs. Host quiesces callers first.
esp_err_t claw_mcp_server_stop(claw_mcp_server_handle_t handle);
// Call after stop, and after borrowers (including Lua VMs) have been quiesced.
esp_err_t claw_mcp_server_delete(claw_mcp_server_handle_t handle);

bool claw_mcp_server_is_running(claw_mcp_server_handle_t handle);
