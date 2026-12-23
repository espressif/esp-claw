/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_ppa.h"

esp_err_t lua_image_ppa_transform(lua_State *L, const lua_image_source_t *src, lua_image_format_t dst_format,
                                  int dst_width, int dst_height, lua_image_view_t *out)
{
    (void)L;
    (void)src;
    (void)dst_format;
    (void)dst_width;
    (void)dst_height;
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t lua_image_ppa_srm(lua_State *L, const lua_image_source_t *src, const lua_image_ppa_srm_t *params,
                            lua_image_view_t *out)
{
    (void)L;
    (void)src;
    (void)params;
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}
