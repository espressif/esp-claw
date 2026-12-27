/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_service_ref.h"
#include "claw_time_sync.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the "time" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_time(lua_State *L);

/**
 * @brief Optional application integrations of the "time" module; every field may be NULL
 */
typedef struct {
    claw_service_ref_handle_t time_sync; /*!< Borrowed time sync service reference; enables time.sync() and clock().sync */
} lua_module_time_config_t;

/**
 * @brief Register the "time" Lua module with optional application integrations
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] config   Optional integrations copied at registration; may be NULL
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_time_register(claw_lua_runtime_handle_t runtime, const lua_module_time_config_t *config);

/**
 * @brief Module registry descriptor for "time"
 *
 *        Optionally bind ctx to a const lua_module_time_config_t that stays valid until installation.
 */
extern const claw_lua_module_desc_t lua_module_time_desc;

#ifdef __cplusplus
}
#endif
