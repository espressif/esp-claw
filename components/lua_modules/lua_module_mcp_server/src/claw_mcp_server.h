/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_runtime.h"
#include "mcp_mdns.h"
#include "claw_app_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum number of string input properties per exported MCP script tool
 */
#define CLAW_MCP_MAX_PROPERTIES 6

/**
 * @brief Maximum number of script tools that can be registered on one MCP server
 */
#define CLAW_MCP_MAX_TOOLS 16

/**
 * @brief Maximum buffer size in bytes for tool, endpoint, and property names, including NUL terminator
 */
#define CLAW_MCP_MAX_NAME 64

/**
 * @brief Maximum buffer size in bytes for tool description strings, including NUL terminator
 */
#define CLAW_MCP_MAX_DESCRIPTION 512

/**
 * @brief Maximum execution timeout in milliseconds for an exported MCP script tool
 */
#define CLAW_MCP_MAX_TIMEOUT_MS 120000

/**
 * @brief Host-owned MCP HTTP server handle
 *
 *        Exports are copied script descriptions executed by claw_lua_runtime, never retained Lua closures.
 */
typedef struct claw_mcp_server_t *claw_mcp_server_handle_t;

/**
 * @brief MCP server creation configuration
 */
typedef struct {
    claw_lua_runtime_handle_t runtime; /*!< Borrowed Lua runtime; must remain valid until all requests stop. Required */
    claw_app_service_handle_t apps;    /*!< Borrowed shared App lifecycle service; optional for script-only hosts */
    mcp_mdns_handle_t discovery;       /*!< Borrowed immutable host identity and mDNS publisher. Required */
    bool development_enabled;          /*!< Explicit host opt-in to file upload and job management tools */
    bool http_stack_in_psram;          /*!< Allocate HTTP server stack in PSRAM; host guarantees cache-safe flash writes */
} claw_mcp_server_config_t;

/**
 * @brief Exported Lua script tool descriptor
 */
typedef struct {
    const char *name;                                /*!< Unique tool name (alphanumeric, '_', '-', '.'; < CLAW_MCP_MAX_NAME). Required */
    const char *description;                         /*!< Human-readable tool description (< CLAW_MCP_MAX_DESCRIPTION). Required */
    const char *path;                                /*!< Absolute script path under a configured storage root. Required */
    const char *properties[CLAW_MCP_MAX_PROPERTIES]; /*!< Unique string argument property names */
    size_t property_count;                           /*!< Number of valid entries in properties (0..CLAW_MCP_MAX_PROPERTIES) */
    uint32_t timeout_ms;                             /*!< Per-call execution timeout in milliseconds (1..CLAW_MCP_MAX_TIMEOUT_MS) */
} claw_mcp_script_config_t;

/**
 * @brief Create an MCP server instance in the stopped state
 *
 * @param[in]  config  Server configuration, copied by the object
 * @param[out] out     Created server handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, out, runtime, or discovery is NULL, or discovery endpoint is invalid
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from mcp_mdns_get_config()
 */
esp_err_t claw_mcp_server_create(const claw_mcp_server_config_t *config, claw_mcp_server_handle_t *out);

/**
 * @brief Register a Lua script as an exported MCP tool
 *
 *        All strings are copied. Registration is allowed only while the server is stopped;
 *        tool names must be unique and must not collide with built-in development tool names.
 *
 * @param[in] handle  MCP server handle
 * @param[in] config  Script tool descriptor
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid handle, config, name, description, path, properties, or timeout_ms
 *       - ESP_ERR_INVALID_STATE  Server is running, control mutex is busy, or tool name is already registered
 *       - ESP_ERR_INVALID_SIZE   Maximum tool capacity (CLAW_MCP_MAX_TOOLS) reached
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_mcp_server_register_script(claw_mcp_server_handle_t handle, const claw_mcp_script_config_t *config);

/**
 * @brief Start the MCP HTTP listener and advertise the mDNS service
 *
 *        Idempotent if already running.
 *
 * @param[in] handle  MCP server handle
 *
 * @return
 *       - ESP_OK                 Started or already running
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Control mutex is busy or HTTP listener handle is stale
 *       - Others                 Error from HTTP listener startup, mcp_mdns_add_service(), or rollback httpd_stop()
 */
esp_err_t claw_mcp_server_start(claw_mcp_server_handle_t handle);

/**
 * @brief Stop the MCP HTTP listener, cancel session-owned jobs, and withdraw mDNS advertisement
 *
 * @note The host must quiesce external callers before stopping.
 *
 * @param[in] handle  MCP server handle
 *
 * @return
 *       - ESP_OK                 Stopped
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Control mutex is busy
 *       - Others                 Error from httpd_stop() or mcp_mdns_remove_service()
 */
esp_err_t claw_mcp_server_stop(claw_mcp_server_handle_t handle);

/**
 * @brief Delete a stopped MCP server instance
 *
 * @note Call only after claw_mcp_server_stop() and after all borrowers (including Lua VMs) are quiesced.
 *
 * @param[in] handle  MCP server handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Server is still running or HTTP listener is still active
 */
esp_err_t claw_mcp_server_delete(claw_mcp_server_handle_t handle);

/**
 * @brief Check whether the MCP server listener is currently running
 *
 * @param[in] handle  MCP server handle, may be NULL
 *
 * @return
 *       - true   Server is running
 *       - false  Server is stopped or handle is NULL
 */
bool claw_mcp_server_is_running(claw_mcp_server_handle_t handle);

#ifdef __cplusplus
}
#endif
