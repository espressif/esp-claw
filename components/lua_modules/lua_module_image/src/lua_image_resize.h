/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lua_image_convert.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LUA_IMAGE_RESIZE_FILTER_NEAREST = 0,
    LUA_IMAGE_RESIZE_FILTER_BILINEAR = 1,
} lua_image_resize_filter_t;

/**
 * @brief Resize @p rect from an already-decoded image view to @p dst_width x @p dst_height,
 *        rotating clockwise by @p angle and mirroring in output space without an intermediate frame.
 *
 * Only RGB565LE and GRAY8 source formats are supported, and the output format matches the source format.
 *
 * On ESP_OK, @p out owns its own buffer (out->owned == true) and must be released with lua_image_release_view().
 */
esp_err_t lua_image_resize_rect_view(lua_State *L, const lua_image_view_t *src, const lua_image_rect_t *rect,
                                     int dst_width, int dst_height, int angle, bool flip_x, bool flip_y,
                                     lua_image_resize_filter_t filter, lua_image_view_t *out);

/**
 * @brief Resize an already-decoded image view to @p dst_width x @p dst_height.
 */
esp_err_t lua_image_resize_view(lua_State *L, const lua_image_view_t *src,
                                int dst_width,
                                int dst_height,
                                lua_image_resize_filter_t filter,
                                lua_image_view_t *out);

#ifdef __cplusplus
}
#endif
