/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "canvas2d_path.h"
#include "esp_err.h"
#include "lauxlib.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief What a path holds, so that a lone rectangle can become a clip rectangle
 */
typedef enum {
    LUA_DISPLAY_PATH_EMPTY = 0, /*!< No segments */
    LUA_DISPLAY_PATH_RECT,      /*!< Exactly one rect() */
    LUA_DISPLAY_PATH_OTHER,     /*!< Anything else */
} lua_display_path_shape_t;

/**
 * @brief Path2D userdata, also embedded in a context as its current path
 */
typedef struct {
    canvas2d_path_handle_t handle;  /*!< Points, from the Lua allocator; NULL once released */
    lua_display_path_shape_t shape; /*!< Shape class */
    float rect[4];                  /*!< x, y, width and height while shape is LUA_DISPLAY_PATH_RECT */
} lua_display_path_t;

/**
 * @brief Create the point storage of a path from the Lua allocator
 *
 * @param[in]  L     Lua state
 * @param[out] path  Path to initialize
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 */
esp_err_t lua_display_path_init(lua_State *L, lua_display_path_t *path);

/**
 * @brief Release the point storage of a path; safe to call again
 *
 * @param[in,out] path  Path
 */
void lua_display_path_release(lua_display_path_t *path);

/**
 * @brief Remove every segment of a path
 *
 * @param[in,out] path  Path
 */
void lua_display_path_clear(lua_display_path_t *path);

/**
 * @brief Get the Path2D at a stack index
 *
 * @param[in] L      Lua state
 * @param[in] index  Stack index
 *
 * @return Path, or NULL if the value is not a Path2D; raises a Lua error for a released one
 */
lua_display_path_t *lua_display_test_path(lua_State *L, int index);

/**
 * @brief Path building methods shared by Path2D and contexts: moveTo, lineTo, quadraticCurveTo,
 *        bezierCurveTo, arc, rect, roundRect and closePath
 */
extern const luaL_Reg lua_display_path_methods[];

/**
 * @brief Register the Path2D metatable and add display.Path2D to the module table on top of the stack
 *
 * @param[in] L  Lua state
 */
void lua_display_path_open(lua_State *L);

#ifdef __cplusplus
}
#endif
