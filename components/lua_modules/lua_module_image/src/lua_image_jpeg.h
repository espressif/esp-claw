/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lua_image_convert.h"
#include "lua.h"

// Writes a new JPEG file: encoded sources are stored as is, pixels stream through the baseline encoder.
esp_err_t lua_image_jpeg_write(lua_State *L, const char *path, const lua_image_source_t *source, size_t *bytes);
