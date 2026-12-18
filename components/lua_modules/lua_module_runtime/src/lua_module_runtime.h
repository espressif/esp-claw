/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the Lua "runtime" introspection module on a Lua runtime
 *
 * @param[in] runtime  Target Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or "runtime" module is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_runtime_register(claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
