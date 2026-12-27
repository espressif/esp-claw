/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_service_ref.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_scheduler.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the `scheduler` Lua module on a Lua runtime
 *
 * @note The host must retain the scheduler service reference until all runtime jobs and module
 *       bindings are destroyed.
 *
 * @param[in] runtime    Target Lua runtime handle
 * @param[in] scheduler  Borrowed scheduler service reference handle; may be NULL (Lua calls report unavailable)
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime already started or `scheduler` already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_scheduler_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t scheduler);

/**
 * @brief Module descriptor for boot-time installation via claw_lua_module_registry_add()
 *
 *        Bind the registry context pointer to the scheduler's claw_service_ref_handle_t.
 */
extern const claw_lua_module_desc_t lua_module_scheduler_desc;

#ifdef __cplusplus
}
#endif
