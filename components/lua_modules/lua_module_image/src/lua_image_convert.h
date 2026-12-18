/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "lua.h"
#include "lua_image_format.h"
#include "lua_image_types.h"

#define LUA_IMAGE_JPEG_QUALITY 80 /* JPEG quality (1-100) shared by conversions and snapshots */
#define LUA_IMAGE_FRAME_CAPS   (MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM)

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Pure C source image description used by the conversion layer.
 */
typedef struct {
    const uint8_t *data;
    size_t bytes;
    int width;
    int height;
    lua_image_format_t format;
    char source_format[8];
} lua_image_source_t;

/**
 * @brief Pixel rectangle inside a source image.
 */
typedef struct {
    int x;
    int y;
    int width;
    int height;
} lua_image_rect_t;

/**
 * @brief Allocate an owned frame or scratch buffer through the runtime's native memory reserve
 *
 * May collect garbage of L, so the frames in use must stay rooted. Release it with free().
 *
 * @return Buffer aligned to LUA_IMAGE_FRAME_ALIGNMENT, or NULL when memory is unavailable
 */
uint8_t *lua_image_alloc_pixels(lua_State *L, size_t bytes);

/**
 * @brief Convert or borrow one requested output format from a source image.
 *
 * Lifetime:
 * - Owned outputs come from lua_image_alloc_pixels() on L.
 * - Always call lua_image_release_view() when ESP_OK is returned.
 * - Borrowed views are valid only while the source image buffer remains valid.
 */
esp_err_t lua_image_convert_view(lua_State *L, const lua_image_source_t *src, lua_image_format_t format, lua_image_view_t *out);

#ifdef __cplusplus
}
#endif
