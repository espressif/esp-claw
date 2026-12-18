/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Interactive console engine handle
 *
 *        Owns the SDK console, stdio IO driver, cooperative REPL worker and cancellable stdin input.
 *        Because SDK console/linenoise and default stdio are process-wide, only one instance may exist at a
 *        time. Serialize lifecycle calls; claw_console_request_stop() may also be called while
 *        the worker executes a command.
 */
typedef struct claw_console_t *claw_console_handle_t;

/**
 * @brief Configuration for creating a claw_console instance
 */
typedef struct {
    const char *prompt;                        /*!< REPL prompt string; required and borrowed until delete */
    const char *banner;                        /*!< Optional startup banner printed once at start; borrowed until delete */
    esp_err_t (*register_commands)(void *ctx); /*!< Required callback invoked after the SDK console is ready */
    void *ctx;                                 /*!< User context passed to register_commands */
} claw_console_config_t;

/**
 * @brief Create and initialize the process-wide console engine
 *
 *        Initializes esp_console, installs the stdio IO driver, registers the built-in `help`
 *        command, invokes config->register_commands(), and configures non-blocking stdin and linenoise
 *        (including terminal probing). Does not implicitly register optional commands such as `file`. If
 *        teardown after a partial initialization failure also fails, *out retains the handle and the
 *        cleanup error is returned.
 *
 * @param[in]  config  Console configuration
 * @param[out] out     Created console handle, cleared to NULL on error unless cleanup fails
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, config->prompt, config->register_commands, or out is NULL
 *       - ESP_ERR_NO_MEM         Out of memory allocating the handle, semaphore, or linenoise buffers
 *       - ESP_ERR_INVALID_STATE  Another console instance already exists
 *       - Others                 Error from esp_console_init(), esp_stdio_install_io_driver(),
 *                                esp_console_register_help_command(), config->register_commands(), or cleanup
 */
esp_err_t claw_console_create(const claw_console_config_t *config, claw_console_handle_t *out);

/**
 * @brief Start the cooperative console REPL worker task
 *
 * @param[in] handle  Console handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  handle is NULL, not initialized, already started, or stopping
 *       - ESP_ERR_NO_MEM         Failed to create the worker task
 */
esp_err_t claw_console_start(claw_console_handle_t handle);

/**
 * @brief Request the console worker to stop reading and exit cooperatively
 *
 *        Safe to call while the worker is executing a command or waiting for input.
 *
 * @param[in] handle  Console handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 */
esp_err_t claw_console_request_stop(claw_console_handle_t handle);

/**
 * @brief Wait for the console worker task to exit
 *
 * @param[in] handle      Console handle
 * @param[in] timeout_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK               Worker has exited or was not running
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Worker did not exit within timeout_ms
 */
esp_err_t claw_console_join(claw_console_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Tear down the SDK console, stdio driver, and console handle
 *
 * @note Requires a joined worker. A join timeout never frees the console, IO, or commands.
 *
 * @param[in] handle  Console handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Worker task is still running
 *       - Others                 Error from esp_console_deregister_help_command() or esp_console_deinit()
 */
esp_err_t claw_console_delete(claw_console_handle_t handle);

/**
 * @brief Register streaming `file read` and `file write` console commands
 *
 * @param[in] handle  Created console handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from esp_console_cmd_register()
 */
esp_err_t claw_console_file_register(claw_console_handle_t handle);

#ifdef __cplusplus
}
#endif
