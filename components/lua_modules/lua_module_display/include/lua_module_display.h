/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "canvas2d_image.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the display Lua module
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_display(lua_State *L);

/**
 * @brief Register the display module and its exit cleanup hook with the Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Failed to create internal synchronization mutex
 *       - Others          Error from claw_lua_runtime_register_module() or claw_lua_runtime_register_cleanup()
 */
esp_err_t lua_module_display_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Lua module descriptor for the display module
 */
extern const claw_lua_module_desc_t lua_module_display_desc;

/**
 * @brief Borrow the pixels of a display.OffscreenCanvas at a Lua stack index
 *
 *        The view is valid only for the duration of the C call that borrowed it. Do not
 *        retain or write the pixels after returning to Lua.
 *
 * @param[in]  L      Lua state
 * @param[in]  index  Lua stack index of the OffscreenCanvas userdata
 * @param[out] out    Read-only image view of the surface pixels
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    L or out is NULL, or the value is not an OffscreenCanvas
 *       - ESP_ERR_INVALID_STATE  The OffscreenCanvas is closed
 */
esp_err_t lua_display_borrow_surface(lua_State *L, int index, canvas2d_image_t *out);

#ifdef __cplusplus
}
#endif
