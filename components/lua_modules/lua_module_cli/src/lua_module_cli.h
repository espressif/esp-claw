/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdio.h>
#include "claw_lua_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Lua CLI module handle
 *
 *        Provides an explicit command allowlist with per-call output budgeting and cancellation without
 *        global console capture.
 */
typedef struct lua_cli_t *lua_cli_handle_t;

/**
 * @brief Per-invocation CLI call context handle
 *
 *        Passed to command callbacks; valid only for the duration of the execute callback.
 */
typedef struct lua_cli_call_t *lua_cli_call_handle_t;

/**
 * @brief Lua CLI module configuration
 */
typedef struct {
    size_t max_commands, max_output_bytes; /*!< Maximum registered commands (1..64) and per-call output bytes (1..65536) */
} lua_cli_config_t;

/**
 * @brief CLI command descriptor registered in the allowlist
 */
typedef struct {
    const char *name;        /*!< Command name (alphanumeric, '_', '-', '.'; < 64 bytes). Required */
    const char *description; /*!< Short command description (< 512 bytes). Required */
    const char *usage;       /*!< Command usage string (< 512 bytes). Required */
    int (*execute)(lua_cli_call_handle_t call, int argc, const char *const *argv, void *user_ctx); /*!< Command handler returning exit code (0 on success). Required */
    void *user_ctx;          /*!< Borrowed until the runtime has closed all VMs and deleted the module */
} lua_cli_command_t;

/**
 * @brief Register the "cli" Lua module on a Lua runtime
 *
 *        The runtime owns the created module and frees it on shutdown.
 *
 * @param[in]  runtime  Lua runtime handle
 * @param[in]  config   CLI module configuration, copied by the module
 * @param[out] out      Borrowed CLI module handle for registering commands
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  runtime, config or out is NULL, or limits are zero or exceed bounds
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_cli_register(claw_lua_runtime_handle_t runtime, const lua_cli_config_t *config,
                                  lua_cli_handle_t *out);

/**
 * @brief Register a command in the CLI allowlist
 *
 *        Command strings are copied; the execute callback and user_ctx are borrowed.
 *
 * @param[in] handle   CLI module handle
 * @param[in] command  Command descriptor
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or command is NULL, or fields are missing, invalid, or too long
 *       - ESP_ERR_INVALID_STATE  CLI allowlist is busy or a command with the same name already exists
 *       - ESP_ERR_INVALID_SIZE   Configured max_commands capacity is full
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_cli_register_command(lua_cli_handle_t handle, const lua_cli_command_t *command);

/**
 * @brief Get the budgeted output stream for the current CLI call
 *
 * @note Callback-only borrowed value. Never retain the call handle or returned stream.
 *
 * @param[in] call  Active CLI call handle
 *
 * @return Output FILE stream for writing command stdout
 */
FILE *lua_cli_call_output(lua_cli_call_handle_t call);

/**
 * @brief Check whether cancellation, deadline expiry, or output overflow occurred
 *
 * @note Callback-only query. Never retain the call handle.
 *
 * @param[in] call  Active CLI call handle
 *
 * @return
 *       - true   Job was cancelled, deadline expired, or output buffer overflowed
 *       - false  Execution may continue
 */
bool lua_cli_call_stop_requested(lua_cli_call_handle_t call);

/**
 * @brief Get the host execution context for the current CLI call
 *
 * @note Callback-only borrowed value. Never retain the call handle or returned context.
 *
 * @param[in] call  Active CLI call handle
 *
 * @return Borrowed execution context, or NULL if unavailable
 */
const claw_execution_context_t *lua_cli_call_context(lua_cli_call_handle_t call);

#ifdef __cplusplus
}
#endif
