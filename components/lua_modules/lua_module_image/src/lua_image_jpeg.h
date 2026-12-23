/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lua_image_convert.h"
#include "lua.h"

/**
 * @brief Store encoded JPEG data as is or stream pixels through the baseline encoder.
 *
 * @param[in] L       Lua state owning the work buffer
 * @param[in] path    New file path, opened exclusively
 * @param[in] source  Source frame, borrowed until this call returns
 * @param[in] opts    Explicit background required for RGBA; may be NULL for other formats
 * @param[out] bytes  Bytes written, or zero on failure
 *
 * @return
 *       - ESP_OK                File written
 *       - ESP_ERR_INVALID_ARG   Invalid arguments or missing RGBA background
 *       - ESP_ERR_INVALID_SIZE  Invalid source size or output exceeds the file limit
 *       - ESP_ERR_NOT_SUPPORTED Unsupported pixel format
 *       - ESP_ERR_NOT_FINISHED  Cancelled
 *       - ESP_ERR_NO_MEM        Work buffer allocation failed
 *       - Others                File or encoder error
 */
esp_err_t lua_image_jpeg_write(lua_State *L, const char *path, const lua_image_source_t *source, const lua_image_color_opts_t *opts, size_t *bytes);
