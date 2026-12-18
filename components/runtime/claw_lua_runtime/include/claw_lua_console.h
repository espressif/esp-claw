/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the `lua` console command
 *
 * @note The borrowed runtime must remain alive until the console is stopped or unregistered.
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  runtime is NULL
 *       - Others               Error from esp_console_cmd_register()
 */
esp_err_t claw_lua_console_register(claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
