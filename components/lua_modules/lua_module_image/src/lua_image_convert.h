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
#define LUA_IMAGE_POLL_PIXELS 2048U

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Reserve the VM's shared time slice before acquiring native pixels. */
void lua_image_processing_init(lua_State *L);

/** @brief Yield when due and check cancellation without raising a Lua error. */
bool lua_image_processing_stopped(lua_State *L);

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
 * @brief Color options for writing a destination pixel.
 */
typedef struct {
    bool has_background; /*!< A background was explicitly supplied, including black. */
    uint32_t background; /*!< Opaque background in 0xRRGGBB order. */
    bool dither;         /*!< Apply ordered dithering when quantizing to RGB565. */
} lua_image_color_opts_t;

/**
 * @brief Expand an RGB565, RGB888, BGR888, GRAY8 or RGBA8888 pixel to straight RGBA.
 *
 * @param[in] p       Source pixel in memory order
 * @param[in] format  Source format, including the byte order for RGB565
 * @param[out] rgba   Four channels, with alpha set to 255 for opaque formats
 */
void lua_image_unpack_pixel(const uint8_t *p, lua_image_format_t format, uint8_t rgba[4]);

// Convert a limited-range YUV sample to three RGB bytes for frame or row output.
void lua_image_yuv_to_rgb(uint8_t y, uint8_t u, uint8_t v, uint8_t rgb[3]);

/**
 * @brief Write a straight RGBA pixel, compositing before quantization for opaque outputs.
 *
 * @note Callers must reject RGBA to opaque conversions without an explicit background.
 * @param[out] p      Destination pixel in memory order
 * @param[in] format  RGB565LE, RGB565BE, RGB888, BGR888, GRAY8 or RGBA8888
 * @param[in] rgba    Straight RGBA channels
 * @param[in] x       Destination column in the dither pattern
 * @param[in] y       Destination row in the dither pattern
 * @param[in] opts    Color options, or NULL for opaque input or RGBA output without dithering
 */
void lua_image_pack_pixel(uint8_t *p, lua_image_format_t format, const uint8_t rgba[4], int x, int y, const lua_image_color_opts_t *opts);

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
 * RGBA input requires RGBA output here; only paths with a background may remove alpha.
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
