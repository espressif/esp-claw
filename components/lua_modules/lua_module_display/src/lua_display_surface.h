/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "canvas2d.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LUA_DISPLAY_SURFACE_MT "display.OffscreenCanvas"

/**
 * @brief OffscreenCanvas pixel formats, in the order of their names
 */
typedef enum {
    LUA_DISPLAY_SURFACE_RGB565 = 0,
    LUA_DISPLAY_SURFACE_RGB888,
    LUA_DISPLAY_SURFACE_ARGB8888,
    LUA_DISPLAY_SURFACE_FORMAT_COUNT,
} lua_display_surface_format_t;

/**
 * @brief OffscreenCanvas userdata
 */
typedef struct {
    canvas2d_handle_t canvas;            /*!< Canvas over pixels, or NULL once closed */
    uint8_t *pixels;                     /*!< Pixel buffer from the Lua allocator */
    size_t bytes;                        /*!< Pixel buffer size */
    int width, height;                   /*!< Dimensions */
    lua_display_surface_format_t format; /*!< Pixel format */
} lua_display_surface_t;

/**
 * @brief Get the pixel format of an OffscreenCanvas as a drawing target
 *
 * @param[in] surface  OffscreenCanvas
 *
 * @return Canvas pixel format
 */
canvas2d_format_t lua_display_surface_format(const lua_display_surface_t *surface);

/**
 * @brief Register the OffscreenCanvas metatable and add display.OffscreenCanvas to the module table on top
 *
 * @param[in] L  Lua state
 */
void lua_display_surface_register(lua_State *L);

#ifdef __cplusplus
}
#endif
