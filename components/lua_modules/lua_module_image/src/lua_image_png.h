/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lua_image_convert.h"
#include "lua.h"

// Reads an owned GRAY8, RGB888 or RGBA8888 view. The caller must release it or transfer ownership.
esp_err_t lua_image_png_read(lua_State *L, const char *path, lua_image_view_t *out);

// Writes a new PNG at compression level 0..9; fails with ESP_ERR_INVALID_STATE when path exists.
esp_err_t lua_image_png_write(lua_State *L, const char *path, const lua_image_source_t *source, int compression, size_t *bytes);
