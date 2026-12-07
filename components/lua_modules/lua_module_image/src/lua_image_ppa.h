/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "lua_image_convert.h"

esp_err_t lua_image_ppa_transform(lua_State *L, const lua_image_source_t *src, lua_image_format_t dst_format, int dst_width, int dst_height,
                                  lua_image_view_t *out);

/**
 * @brief Crop @p rect from @p src and rotate it clockwise by @p angle (0, 90, 180 or 270) in one PPA pass.
 *
 * Returns ESP_ERR_NOT_SUPPORTED when the PPA cannot handle the format, alignment or
 * conversion, so the caller can fall back to the CPU path.
 */
esp_err_t lua_image_ppa_crop_rotate(lua_State *L, const lua_image_source_t *src, const lua_image_rect_t *rect, int angle, lua_image_format_t dst_format,
                                    lua_image_view_t *out);
