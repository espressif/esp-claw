/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lua_image.h"
#include "lua_image_convert.h"

// Native allocations can run Lua finalizers. Pin the store before borrowing pixels.
typedef struct {
    struct lua_image_store *store;
    lua_image_source_t pixels;
    int64_t timestamp_us;
} lua_image_input_t;

bool lua_image_pin_input(lua_State *L, int index, lua_image_input_t *input);
int lua_image_convert_frame(lua_State *L, const lua_image_input_t *input, lua_image_format_t format);
int lua_image_receive_frame(lua_State *L);

// Transfers an owned view to an already prepared userdata or releases it on failure.
esp_err_t lua_image_adopt_view(lua_image_frame_handle_t frame, lua_image_view_t *view, int64_t timestamp_us);
