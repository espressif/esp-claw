/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "lua_image_convert.h"

typedef struct {
    lua_image_rect_t crop;
    int dst_width;
    int dst_height;
    int angle; /* Clockwise degrees: 0, 90, 180 or 270. */
    bool flip_x;
    bool flip_y;
    lua_image_format_t dst_format;
} lua_image_ppa_srm_t;

esp_err_t lua_image_ppa_transform(lua_State *L, const lua_image_source_t *src, lua_image_format_t dst_format, int dst_width, int dst_height,
                                  lua_image_view_t *out);

/**
 * @brief Crop, scale, rotate and mirror @p src into @p params->dst_format in one PPA SRM pass.
 *
 * Returns ESP_ERR_NOT_SUPPORTED when the PPA cannot handle the format, scaling, alignment or
 * conversion, so the caller can fall back to the CPU path.
 */
esp_err_t lua_image_ppa_srm(lua_State *L, const lua_image_source_t *src, const lua_image_ppa_srm_t *params, lua_image_view_t *out);
