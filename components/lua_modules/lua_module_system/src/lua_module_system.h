/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_restart.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the "system" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_system(lua_State *L);

/**
 * @brief Optional application integrations of the "system" module; every field may be NULL
 */
typedef struct {
    claw_restart_handle_t restart; /*!< Borrowed restart scheduler, outliving the runtime; enables system.restart() and system.cancel_restart() */
} lua_module_system_config_t;

/**
 * @brief Register the "system" Lua module with optional application integrations
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] config   Optional integrations copied at registration; may be NULL
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_system_register(claw_lua_runtime_handle_t runtime, const lua_module_system_config_t *config);

/**
 * @brief Module registry descriptor for "system"
 *
 *        Optionally bind ctx to a const lua_module_system_config_t that stays valid until installation.
 */
extern const claw_lua_module_desc_t lua_module_system_desc;

#ifdef __cplusplus
}
#endif
