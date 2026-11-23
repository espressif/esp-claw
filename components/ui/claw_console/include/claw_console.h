/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Own the console engine and its cooperative worker. SDK console/linenoise and
// default stdio are process-wide, so only one owner may exist. Serialize lifecycle
// calls; request_stop may also be called while the worker executes a command.
#pragma once
#include "esp_err.h"
#include <stdint.h>
typedef struct claw_console_t *claw_console_handle_t;
typedef struct {
    const char *prompt;                        // Required; borrowed until delete.
    const char *banner;                        // Optional; borrowed until delete and printed once at start.
    esp_err_t (*register_commands)(void *ctx); // Required; called after the SDK console is ready.
    void *ctx;
} claw_console_config_t;
esp_err_t claw_console_create(const claw_console_config_t *config, claw_console_handle_t *out);
esp_err_t claw_console_start(claw_console_handle_t handle);
esp_err_t claw_console_request_stop(claw_console_handle_t handle);
esp_err_t claw_console_join(claw_console_handle_t handle, uint32_t timeout_ms);
// Requires a joined worker. A timeout never frees the console, IO or commands.
esp_err_t claw_console_delete(claw_console_handle_t handle);
