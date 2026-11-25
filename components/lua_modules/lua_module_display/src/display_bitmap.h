/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "display_raster.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Source pixel format for bitmap blitting
 */
typedef enum {
    DISPLAY_BITMAP_RGB565 = 0, /*!< Little-endian RGB565 (2 bytes per pixel) */
    DISPLAY_BITMAP_BGR888,     /*!< Packed BGR888 (3 bytes per pixel) */
    DISPLAY_BITMAP_RGB888,     /*!< Packed RGB888 (3 bytes per pixel) */
} display_bitmap_format_t;

/**
 * @brief Scaling and fitting mode for bitmap drawing
 */
typedef enum {
    DISPLAY_BITMAP_RAW = 0, /*!< Draw unscaled using the source extent */
    DISPLAY_BITMAP_CONTAIN, /*!< Scale uniformly to fit inside destination box, centered */
    DISPLAY_BITMAP_COVER,   /*!< Scale uniformly to cover destination box, center-cropped */
    DISPLAY_BITMAP_STRETCH, /*!< Scale independently to fill destination box */
    DISPLAY_BITMAP_CROP,    /*!< Draw unscaled, clamped to the destination dimensions */
} display_bitmap_mode_t;

/**
 * @brief Borrowed read-only bitmap buffer descriptor
 */
typedef struct {
    const uint8_t *pixels;          /*!< Pointer to source pixel buffer */
    size_t length, stride;          /*!< Total buffer length and row stride in bytes (0 stride means tightly packed) */
    int width, height;              /*!< Source bitmap width and height in pixels */
    display_bitmap_format_t format; /*!< Source pixel format */
} display_bitmap_view_t;

/**
 * @brief Options controlling bitmap placement, cropping, scaling and blending
 */
typedef struct {
    display_bitmap_mode_t mode;                           /*!< Scaling and fitting mode */
    int width, height;                                    /*!< Destination width and height in pixels (0 selects source extent) */
    int source_x, source_y, source_width, source_height;  /*!< Source sub-rectangle in pixels (0 width/height extends to edge) */
    uint8_t opacity;                                      /*!< Global opacity [0, 255]; 0 skips drawing, 255 is fully opaque */
} display_bitmap_options_t;

/**
 * @brief Draw a bitmap onto a display raster
 *
 *        Zero destination dimensions select the source extent. Passing NULL for options draws
 *        with opaque DISPLAY_BITMAP_RAW defaults.
 *
 * @param[in,out] r        Target raster
 * @param[in]     x        Destination X coordinate in logical pixels
 * @param[in]     y        Destination Y coordinate in logical pixels
 * @param[in]     view     Source bitmap descriptor
 * @param[in]     options  Draw options, or NULL for opaque RAW defaults
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   Invalid raster, view, format, mode, or negative/out-of-range coordinates
 *       - ESP_ERR_INVALID_SIZE  Stride or buffer length invalid, size overflow, or source rectangle out of bounds
 */
esp_err_t display_bitmap_draw(display_raster_t *r, int x, int y, const display_bitmap_view_t *view,
                              const display_bitmap_options_t *options);

#ifdef __cplusplus
}
#endif
