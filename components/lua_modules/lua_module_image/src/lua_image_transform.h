/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "lua_image_convert.h"
#include "lua_image_resize.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Crop, resize, rotate clockwise, mirror and convert decoded pixels in one CPU pass.
 * @note Keep the source rooted during allocation. Release a successful result with lua_image_release_view().
 *
 * @param[in] L           Lua state for allocation and cancellation
 * @param[in] src         Borrowed, tightly packed source
 * @param[in] rect        Source crop rectangle
 * @param[in] dst_width   Scaled width before rotation
 * @param[in] dst_height  Scaled height before rotation
 * @param[in] angle       Clockwise rotation in degrees (0, 90, 180 or 270)
 * @param[in] flip_x      Mirror horizontally after rotation
 * @param[in] flip_y      Mirror vertically after rotation
 * @param[in] filter      Scaling filter
 * @param[in] format      Destination pixel format
 * @param[in] opts        Non-NULL color options; flattening RGBA requires a background
 * @param[out] out        Owned view; dimensions swap for 90 and 270 degrees
 *
 * @return
 *      - ESP_OK                 Output ready
 *      - ESP_ERR_INVALID_ARG    Invalid pointer, angle, filter or missing background
 *      - ESP_ERR_INVALID_SIZE   Invalid dimensions, crop or source capacity
 *      - ESP_ERR_NOT_SUPPORTED  Unsupported pixel format
 *      - ESP_ERR_NO_MEM         Output allocation failed
 *      - ESP_ERR_NOT_FINISHED   Cancellation requested
 */
esp_err_t lua_image_transform_pixels(lua_State *L, const lua_image_source_t *src, const lua_image_rect_t *rect,
                                     int dst_width, int dst_height, int angle, bool flip_x, bool flip_y,
                                     lua_image_resize_filter_t filter, lua_image_format_t format,
                                     const lua_image_color_opts_t *opts, lua_image_view_t *out);

#ifdef __cplusplus
}
#endif
