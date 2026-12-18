/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "agent_host.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the Lua "agent" session control module on a Lua runtime
 *
 * @note The borrowed service must outlive runtime and every VM created by it.
 *
 * @param[in] runtime  Target Lua runtime handle
 * @param[in] service  Borrowed agent host service handle; must not be NULL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime or service is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or "agent" module is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_agent_register(claw_lua_runtime_handle_t runtime, agent_host_handle_t service);

/**
 * @brief Module descriptor for the Lua "agent" module
 *
 * @note Bind descriptor install ctx to an agent_host_handle_t.
 */
extern const claw_lua_module_desc_t lua_module_agent_desc;

#ifdef __cplusplus
}
#endif
