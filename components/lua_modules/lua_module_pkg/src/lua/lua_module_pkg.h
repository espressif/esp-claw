/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_service_ref.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the "pkg" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_pkg(lua_State *L);

/**
 * @brief Register the "pkg" Lua module
 *
 *        pkg.watch() handles hold a reference lease until closed or collected, so the package manager can be
 *        stopped while VMs run but deleted only after the runtime.
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] service  Borrowed package manager reference from claw_pkg_get_ref(); must outlive the runtime
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  service is NULL
 *       - Others               Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_pkg_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t service);

/**
 * @brief Module registry descriptor for "pkg"
 *
 * @note Bind descriptor install ctx to the claw_service_ref_handle_t returned by claw_pkg_get_ref().
 */
extern const claw_lua_module_desc_t lua_module_pkg_desc;

#ifdef __cplusplus
}
#endif
