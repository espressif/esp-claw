/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the Lua "skill" package management module on a Lua runtime
 *
 * @param[in] runtime  Target Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or "skill" module is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_skill_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Module descriptor for the Lua "skill" module
 */
extern const claw_lua_module_desc_t lua_module_skill_desc;

#ifdef __cplusplus
}
#endif
