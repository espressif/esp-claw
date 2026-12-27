/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_event_router.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the `router` Lua module on a Lua runtime
 *
 * @note The borrowed router handle must outlive the runtime's jobs and module registration.
 *
 * @param[in] runtime  Target Lua runtime handle
 * @param[in] router   Borrowed event router handle; may be NULL (Lua calls report unavailable)
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime already started or `router` already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_router_register(claw_lua_runtime_handle_t runtime, claw_event_router_handle_t router);

/**
 * @brief Module descriptor for boot-time installation via claw_lua_module_registry_add()
 *
 *        Bind the registry context pointer to the claw_event_router_handle_t instance.
 */
extern const claw_lua_module_desc_t lua_module_router_desc;

#ifdef __cplusplus
}
#endif
