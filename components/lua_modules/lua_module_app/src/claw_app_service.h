/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "app_registry.h"
#include "claw_lua_runtime.h"
#include "claw_lua_ipc.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Shared App lifecycle and command service handle
 *
 *        Coordinates App execution, package management, and inter-App/native command dispatch for
 *        Launcher, Lua package management, and MCP development.
 */
typedef struct claw_app_service_t *claw_app_service_handle_t;

/**
 * @brief App service configuration
 */
typedef struct {
    claw_lua_runtime_handle_t runtime; /*!< Borrowed Lua runtime used to execute App jobs; required */
} claw_app_service_config_t;

/**
 * @brief Create an App service instance
 *
 * @param[in]  config  Service configuration
 * @param[out] out     Created App service handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, config->runtime, or out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_app_service_create(const claw_app_service_config_t *config, claw_app_service_handle_t *out);

/**
 * @brief Delete an App service instance
 *
 *        Installed packages on storage persist.
 *
 * @note Quiesce callers and drain the Lua runtime before deleting.
 *
 * @param[in] handle  App service handle; NULL is ignored
 *
 * @return
 *       - ESP_OK  On success, or handle is NULL
 */
esp_err_t claw_app_service_delete(claw_app_service_handle_t handle);

/**
 * @brief Serialize registered Apps as a JSON array string
 *
 * @param[in]  handle    App service handle
 * @param[out] out_json  Caller-owned JSON string; release with free()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out_json is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from app_registry_foreach()
 */
esp_err_t claw_app_service_list(claw_app_service_handle_t handle, char **out_json);

/**
 * @brief Return the shared execution context used by Launcher and host-triggered desktop App control
 *
 * @return Borrowed static execution context owned by claw_app_service
 */
const claw_execution_context_t *claw_app_service_desktop_context(void);

/**
 * @brief Conflict-handling policy when starting an App
 */
typedef enum {
    CLAW_APP_START_STRICT = 0,       /*!< Fail with CLAW_LUA_ERR_BUSY if a conflicting App is running */
    CLAW_APP_START_REPLACE,          /*!< Cancel conflicting foreground Apps owned by context and retry briefly */
    CLAW_APP_START_REUSE_OR_REPLACE, /*!< Reuse the same running non-stopping App if owned by context; otherwise replace foreground Apps (background Apps only reuse or return CLAW_LUA_ERR_BUSY) */
} claw_app_start_mode_t;

/**
 * @brief Start an installed App on the Lua runtime
 *
 * @param[in]  handle     App service handle
 * @param[in]  app_id     Valid App identifier
 * @param[in]  args_json  Optional JSON argument override; NULL uses manifest default args
 * @param[in]  mode       Conflict-handling mode for running instances
 * @param[in]  context    Trusted execution context for job submission
 * @param[out] out_id     Existing (when reused) or newly submitted Lua job identifier
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, app_id, context, or out_id is invalid
 *       - ESP_ERR_NOT_FOUND    app_id is not registered
 *       - ESP_ERR_TIMEOUT      Timed out acquiring the service lock
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - CLAW_LUA_ERR_BUSY    App or foreground display slot is already occupied
 *       - Others               Error from app_registry_foreach() or claw_lua_ipc_submit()
 */
esp_err_t claw_app_service_start(claw_app_service_handle_t handle, const char *app_id, const char *args_json,
                                 claw_app_start_mode_t mode, const claw_execution_context_t *context,
                                 claw_lua_job_id_t out_id);

/**
 * @brief Stop a running App instance owned by the given execution context
 *
 *        When app_id is NULL, stops the currently running foreground App owned by context.
 *
 * @param[in]  handle        App service handle
 * @param[in]  app_id        Valid App identifier, or NULL to target the active foreground App
 * @param[in]  context       Trusted execution context that owns the target App job
 * @param[out] stopped_id    Optional buffer receiving the stopped App id on ESP_OK
 * @param[in]  stopped_size  Byte capacity of stopped_id when non-NULL
 *
 * @return
 *       - ESP_OK               Cancellation requested
 *       - ESP_ERR_INVALID_ARG  handle or context is invalid, or non-NULL app_id is malformed
 *       - ESP_ERR_TIMEOUT      Timed out acquiring the service lock
 *       - ESP_ERR_NOT_FOUND    Matching App is not running
 *       - ESP_ERR_NOT_ALLOWED  Matching App belongs to a different execution context
 */
esp_err_t claw_app_service_stop(claw_app_service_handle_t handle, const char *app_id,
                                const claw_execution_context_t *context, char *stopped_id, size_t stopped_size);

/**
 * @brief Query a desktop App job snapshot JSON by job identifier
 *
 * @param[in]  handle    App service handle
 * @param[in]  job_id    Submitted App job identifier
 * @param[in]  context   Trusted execution context that owns the App job
 * @param[out] out_json  Caller-owned JSON snapshot string; release with free()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, job_id, context, or out_json is NULL/empty
 *       - ESP_ERR_NOT_FOUND    Matching job not visible in context
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_app_service_status(claw_app_service_handle_t handle, const char *job_id,
                                  const claw_execution_context_t *context, char **out_json);

/**
 * @brief Publish a staged App package in the DATA root when the App is not running
 *
 * @param[in] handle  App service handle
 * @param[in] app_id  Valid App identifier
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL or app_id is invalid
 *       - ESP_ERR_TIMEOUT      Timed out acquiring the service lock
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - CLAW_LUA_ERR_BUSY    App currently has an active Lua job
 *       - Others               Error from app_registry_publish() or runtime job inspection
 */
esp_err_t claw_app_service_publish(claw_app_service_handle_t handle, const char *app_id);

/**
 * @brief Install or replace an App package from a staging directory when the App is not running
 *
 * @param[in]  handle  App service handle
 * @param[in]  config  Installation configuration
 * @param[out] out     Installation result (revision and cleanup status)
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, config, or config->app_id is invalid
 *       - ESP_ERR_TIMEOUT      Timed out acquiring the service lock
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - CLAW_LUA_ERR_BUSY    App currently has an active Lua job
 *       - Others               Error from app_registry_install() or runtime job inspection
 */
esp_err_t claw_app_service_install(claw_app_service_handle_t handle, const app_registry_install_config_t *config,
                                   app_registry_install_result_t *out);

/**
 * @brief Remove a runtime-installed App package when the App is not running
 *
 * @param[in] handle             App service handle
 * @param[in] app_id             Valid App identifier
 * @param[in] expected_revision  Optional expected package revision; NULL skips revision check
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL or app_id is invalid
 *       - ESP_ERR_INVALID_STATE  Revision mismatch or App is read-only
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the service lock
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - CLAW_LUA_ERR_BUSY      App currently has an active Lua job
 *       - Others                 Error from app_registry_revision(), app_registry_remove(), or runtime job inspection
 */
esp_err_t claw_app_service_remove(claw_app_service_handle_t handle, const char *app_id, const char *expected_revision);

/**
 * @brief Maximum byte length of an encoded App command packet or reply JSON
 */
#define CLAW_APP_COMMAND_BYTES 1536

/**
 * @brief Byte capacity of a hex App command identifier string, including NUL
 */
#define CLAW_APP_COMMAND_ID_SIZE 17

/**
 * @brief NUL-terminated App command correlation identifier buffer
 */
typedef char claw_app_command_id_t[CLAW_APP_COMMAND_ID_SIZE];

/**
 * @brief Authenticated sender identity for App commands and result queries
 */
typedef struct {
    const char *instance;                 /*!< Direct App sender job id from Runtime; NULL for native ingress */
    const char *rule;                     /*!< Native ingress Router rule id; NULL for App-to-App sends */
    const claw_execution_context_t *host; /*!< Trusted execution context for native ingress and result queries */
} claw_app_command_source_t;

/**
 * @brief Send an authorized command to a running App instance
 *
 * @param[in]  handle        App service handle
 * @param[in]  source        Sender identity used for manifest ACL authorization
 * @param[in]  app_id        Valid target App identifier
 * @param[in]  command       Valid command name declared in the target App's manifest
 * @param[in]  payload_json  Pre-encoded JSON value string for the command payload
 * @param[out] reply_id      Optional buffer receiving the command id when a reply is expected; NULL for fire-and-forget
 *
 * @return
 *       - ESP_OK                 Command enqueued on the target App's inbox
 *       - ESP_ERR_INVALID_ARG    handle, source, app_id, command, or payload_json is invalid
 *       - ESP_ERR_INVALID_SIZE   payload_json or encoded command packet exceeds CLAW_APP_COMMAND_BYTES
 *       - ESP_ERR_NOT_FOUND      Target App is not running or its endpoint is closed
 *       - ESP_ERR_NOT_ALLOWED    Sender is not permitted by the target App's command ACL
 *       - ESP_ERR_NOT_FINISHED   Command lock busy during nonblocking Router rule dispatch
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the command lock
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - CLAW_LUA_ERR_BUSY      Reply table full, command id space exhausted, or target inbox full
 *       - Others                 Error from claw_lua_ipc_send_typed()
 */
esp_err_t claw_app_service_send_command(claw_app_service_handle_t handle, const claw_app_command_source_t *source,
                                        const char *app_id, const char *command, const char *payload_json, claw_app_command_id_t reply_id);

/**
 * @brief Receive the next queued App command packet from an IPC endpoint
 *
 *        Marks any tracked reply record as received if its deadline has not expired.
 *
 * @param[in]  handle    App service handle
 * @param[in]  endpoint  Receiver App's IPC endpoint handle
 * @param[out] buffer    Output buffer receiving the command id prefix followed by JSON packet bytes
 * @param[in]  capacity  Capacity of buffer in bytes
 * @param[out] length    Actual number of bytes written to buffer
 *
 * @return
 *       - ESP_OK                    Command packet received
 *       - ESP_ERR_INVALID_ARG       handle, endpoint, buffer, or length is NULL
 *       - ESP_ERR_TIMEOUT           Tracked reply record expired or was already pruned
 *       - ESP_ERR_NOT_FINISHED      Endpoint inbox is empty
 *       - ESP_ERR_INVALID_STATE     Endpoint is closed
 *       - ESP_ERR_INVALID_SIZE      buffer capacity is smaller than the queued packet
 *       - ESP_ERR_INVALID_RESPONSE  Queued IPC item is not an App command packet
 *       - ESP_ERR_NOT_SUPPORTED     Endpoint has no inbox configured
 */
esp_err_t claw_app_service_receive_command(claw_app_service_handle_t handle, claw_lua_ipc_handle_t endpoint,
                                           char *buffer, size_t capacity, size_t *length);

/**
 * @brief Submit a reply JSON payload for a received App command
 *
 * @param[in] handle    App service handle
 * @param[in] instance  Replying App instance job id
 * @param[in] id        Command identifier received with the command
 * @param[in] json      Pre-encoded JSON reply value string
 *
 * @return
 *       - ESP_OK                 Reply recorded
 *       - ESP_ERR_NOT_ALLOWED    handle, instance, id, or json is NULL
 *       - ESP_ERR_INVALID_SIZE   json length is >= CLAW_APP_COMMAND_BYTES
 *       - ESP_ERR_NOT_FOUND      Command id unknown, not owned by instance, not received, or target closed
 *       - ESP_ERR_INVALID_STATE  Command was already replied to
 *       - ESP_ERR_TIMEOUT        Reply window expired
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_app_service_reply(claw_app_service_handle_t handle, const char *instance, const char *id, const char *json);

/**
 * @brief Query the status and optional reply value of a previously sent App command
 *
 * @param[in]  handle    App service handle
 * @param[in]  source    Caller identity authorized to read the command result
 * @param[in]  id        Command identifier returned by claw_app_service_send_command()
 * @param[out] out_json  Caller-owned JSON status object; release with free()
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, source, id, or out_json is NULL
 *       - ESP_ERR_NOT_FOUND    Command id not found, expired, or caller is not authorized
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_app_service_command_result(claw_app_service_handle_t handle, const claw_app_command_source_t *source,
                                          const char *id, char **out_json);

#ifdef __cplusplus
}
#endif
