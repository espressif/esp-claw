/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "lua_image_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Sampling filter for a scaled image. */
typedef enum {
    LUA_IMAGE_RESIZE_FILTER_NEAREST = 0,  /*!< Use the top-left sample. */
    LUA_IMAGE_RESIZE_FILTER_BILINEAR = 1, /*!< Blend four samples with premultiplied alpha. */
} lua_image_resize_filter_t;

/** @brief Sample a span of aligned native RGB565 pixels with Q16 coordinates and pixel strides. */
void lua_image_resize_rgb565_span(uint16_t *dst, const uint16_t *row, int count, int width, size_t stride,
                                  size_t dy, uint32_t sx, uint32_t step, uint16_t fy);

/**
 * @brief Interpolate one pixel inside a validated crop.
 *
 * @param[in] src     Base sample
 * @param[in] dx      Byte offset to the next column sample, zero at the crop edge
 * @param[in] dy      Byte offset to the next row sample, zero at the crop edge
 * @param[in] fx      Column fraction in Q16
 * @param[in] fy      Row fraction in Q16
 * @param[in] format  Source pixel format
 * @param[out] rgba   Straight-alpha sample
 */
void lua_image_bilinear_sample(const uint8_t *src, size_t dx, size_t dy, uint16_t fx, uint16_t fy,
                               lua_image_format_t format, uint8_t rgba[4]);

#ifdef __cplusplus
}
#endif
