/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "lua_image_convert.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Crop @p rect from @p src on the CPU, rotate it clockwise by @p angle, and mirror if requested.
 *
 * Only GRAY8 and RGB565LE sources are supported and the output keeps the source
 * format. @p angle must be 0, 90, 180 or 270; width and height swap for 90 and 270 before applying
 * @p flip_x and @p flip_y in the output coordinate space.
 *
 * On ESP_OK, @p out owns its buffer and must be released with lua_image_release_view().
 */
esp_err_t lua_image_transform_view(lua_State *L, const lua_image_view_t *src, const lua_image_rect_t *rect,
                                   int angle, bool flip_x, bool flip_y, lua_image_view_t *out);

#ifdef __cplusplus
}
#endif
