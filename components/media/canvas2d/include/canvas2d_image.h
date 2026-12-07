/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "canvas2d.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Source image pixel format
 */
typedef enum {
    CANVAS2D_IMAGE_RGB565 = 0, /*!< Little-endian RGB565, 2 bytes per pixel */
    CANVAS2D_IMAGE_BGR888,     /*!< Blue, green, red bytes */
    CANVAS2D_IMAGE_RGB888,     /*!< Red, green, blue bytes */
    CANVAS2D_IMAGE_ARGB8888,   /*!< Premultiplied blue, green, red, alpha bytes, as drawn by an ARGB8888 canvas */
} canvas2d_image_format_t;

/**
 * @brief Placement of the source region in the destination box
 */
typedef enum {
    CANVAS2D_IMAGE_RAW = 0, /*!< Natural size; the destination size is ignored */
    CANVAS2D_IMAGE_CONTAIN, /*!< Uniformly scaled to fit inside the box, centered */
    CANVAS2D_IMAGE_COVER,   /*!< Uniformly scaled to cover the box, center-cropped */
    CANVAS2D_IMAGE_STRETCH, /*!< Scaled independently to fill the box */
    CANVAS2D_IMAGE_CROP,    /*!< Natural size, limited to the box from the top left */
} canvas2d_image_mode_t;

/**
 * @brief Borrowed read-only source image
 */
typedef struct {
    const uint8_t *pixels;          /*!< Source pixels */
    size_t length;                  /*!< Total buffer length in bytes */
    size_t stride;                  /*!< Row stride in bytes; 0 means tightly packed */
    int width;                      /*!< Width in pixels */
    int height;                     /*!< Height in pixels */
    canvas2d_image_format_t format; /*!< Pixel format */
} canvas2d_image_t;

/**
 * @brief Image placement, cropping and blending options
 */
typedef struct {
    canvas2d_image_mode_t mode; /*!< Placement mode */
    int width;                  /*!< Destination box width in user units; 0 selects the source region width */
    int height;                 /*!< Destination box height in user units; 0 selects the source region height */
    int source_x;               /*!< Source region left edge */
    int source_y;               /*!< Source region top edge */
    int source_width;           /*!< Source region width; 0 extends to the image edge */
    int source_height;          /*!< Source region height; 0 extends to the image edge */
    uint8_t opacity;            /*!< Global opacity; 0 draws nothing */
} canvas2d_image_options_t;

/**
 * @brief Draw an image with its destination box at (x, y), its device edges rounded to whole pixels
 *
 * @param[in] handle   Canvas handle
 * @param[in] x        Destination left edge
 * @param[in] y        Destination top edge
 * @param[in] image    Source image
 * @param[in] options  Options, or NULL for opaque CANVAS2D_IMAGE_RAW
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   NULL handle or image, invalid format or mode, non-finite position, or invalid options
 *       - ESP_ERR_INVALID_SIZE  Stride or buffer length too small, size overflow, or source region out of bounds
 */
esp_err_t canvas2d_draw_image(canvas2d_handle_t handle, float x, float y, const canvas2d_image_t *image,
                              const canvas2d_image_options_t *options);

/**
 * @brief Transformed image drawing options
 */
typedef struct {
    canvas2d_affine_t transform; /*!< Maps source-region pixel coordinates to user coordinates */
    int source_x;                /*!< Source region left edge */
    int source_y;                /*!< Source region top edge */
    int source_width;            /*!< Source region width; 0 extends to the image edge */
    int source_height;           /*!< Source region height; 0 extends to the image edge */
    uint8_t opacity;             /*!< Global opacity; 0 draws nothing */
    bool smooth;                 /*!< true filters bilinearly with anti-aliased edges, false samples the nearest pixel */
} canvas2d_transform_options_t;

/**
 * @brief Draw a source region of an image through an affine transform
 *
 *        Pixel centers are mapped back into the source region; a singular transform draws nothing.
 *
 * @param[in] handle   Canvas handle
 * @param[in] image    Source image
 * @param[in] options  Transform, source region and filtering options
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   NULL argument, invalid format, non-finite transform, or invalid source region
 *       - ESP_ERR_INVALID_SIZE  Stride or buffer length too small, size overflow, or source region out of bounds
 */
esp_err_t canvas2d_draw_image_transformed(canvas2d_handle_t handle, const canvas2d_image_t *image,
                                          const canvas2d_transform_options_t *options);

#ifdef __cplusplus
}
#endif
