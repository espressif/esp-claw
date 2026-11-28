/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_service_ref.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_time_sync.h"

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
 * @brief Persist a request to format the writable DATA storage during the next boot
 *
 * @param[in] ctx  storage_format_ctx from lua_module_system_config_t
 *
 * @return
 *       - ESP_OK  The request is durable and will be applied before services start on the next boot
 *       - Others  The request was not recorded
 */
typedef esp_err_t (*lua_module_system_storage_format_cb_t)(void *ctx);

/**
 * @brief Optional application integrations of the "system" module; every field may be NULL
 */
typedef struct {
    claw_service_ref_handle_t time_sync;                          /*!< Borrowed time sync service reference */
    lua_module_system_storage_format_cb_t request_storage_format; /*!< Enables system.format_storage() */
    void *storage_format_ctx;                                     /*!< Context passed to request_storage_format */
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
 *       - Others          Error from esp_timer_create() or claw_lua_runtime_register_module()
 */
esp_err_t lua_module_system_register_with_config(claw_lua_runtime_handle_t runtime, const lua_module_system_config_t *config);

/**
 * @brief Register the "system" Lua module without time sync integration
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from esp_timer_create() or claw_lua_runtime_register_module()
 */
esp_err_t lua_module_system_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Module registry descriptor for "system"
 *
 *        Optionally bind ctx to a const lua_module_system_config_t that stays valid until installation.
 */
extern const claw_lua_module_desc_t lua_module_system_desc;

#ifdef __cplusplus
}
#endif
