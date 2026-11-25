/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Explicit command allowlist with per-call output and cancellation; no global console capture.
#pragma once
#include <stdio.h>
#include "claw_lua_module.h"
typedef struct lua_cli_t *lua_cli_handle_t;
typedef struct lua_cli_call_t *lua_cli_call_handle_t;
typedef struct {
    size_t max_commands, max_output_bytes;
} lua_cli_config_t;
typedef struct {
    const char *name;
    const char *description;
    const char *usage;
    int (*execute)(lua_cli_call_handle_t call, int argc, const char *const *argv, void *user_ctx);
    void *user_ctx; // Borrowed until the runtime has closed all VMs and deleted the module.
} lua_cli_command_t;
// Runtime owns the returned module. Command strings are copied; callbacks/context are borrowed.
esp_err_t lua_module_cli_register(claw_lua_runtime_handle_t runtime, const lua_cli_config_t *config,
                                  lua_cli_handle_t *out);
esp_err_t lua_cli_register_command(lua_cli_handle_t handle, const lua_cli_command_t *command);
// Callback-only borrowed values. Never retain the call, argv, stream or context.
FILE *lua_cli_call_output(lua_cli_call_handle_t call);
bool lua_cli_call_stop_requested(lua_cli_call_handle_t call);
const claw_execution_context_t *lua_cli_call_context(lua_cli_call_handle_t call);
