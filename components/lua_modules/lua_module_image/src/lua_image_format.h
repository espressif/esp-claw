/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "lua_image_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Get the FOURCC of a format
 *
 * @param[in] format  Format
 *
 * @return Static FOURCC string, or NULL for an invalid format
 */
const char *lua_image_format_fourcc(lua_image_format_t format);

/**
 * @brief Get the diagnostic name of a format
 *
 * @param[in] format  Format
 *
 * @return Static name, or "UNKNOWN" for an invalid format
 */
const char *lua_image_format_name(lua_image_format_t format);

/**
 * @brief Get the bytes per pixel of a raw pixel format
 *
 * @param[in] format  Format
 *
 * @return Bytes per pixel, or 0 for encoded or invalid formats
 */
size_t lua_image_format_bytes_per_pixel(lua_image_format_t format);

#ifdef __cplusplus
}
#endif
