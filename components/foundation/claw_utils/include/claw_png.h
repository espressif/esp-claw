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

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Input pixel format accepted by claw_png_write()
 */
typedef enum {
    CLAW_PNG_RGB565LE, /*!< 16-bit RGB565, little-endian */
    CLAW_PNG_RGB888,   /*!< 24-bit RGB888 */
    CLAW_PNG_BGR888,   /*!< 24-bit BGR888 */
    CLAW_PNG_RGB565BE, /*!< 16-bit RGB565, big-endian */
    CLAW_PNG_GRAY8,    /*!< 8-bit grayscale */
    CLAW_PNG_YUYV,     /*!< 16-bit YUYV 4:2:2 (requires even width) */
    CLAW_PNG_UYVY,     /*!< 16-bit UYVY 4:2:2 (requires even width) */
} claw_png_format_t;

/**
 * @brief Configuration for streaming a lossless RGB PNG file
 */
typedef struct {
    const char *path;             /*!< Exclusive destination file path; caller validates filesystem authority */
    const uint8_t *pixels;        /*!< Source pixel buffer */
    uint32_t width, height;       /*!< Image width and height in pixels (both non-zero) */
    size_t stride;                /*!< Source row stride in bytes */
    claw_png_format_t format;     /*!< Pixel format of pixels */
    uint8_t *row_buffer;          /*!< Caller-owned scratch buffer, at least width * 3 + 6 bytes */
    size_t row_capacity;          /*!< Size of row_buffer in bytes */
    size_t max_bytes;             /*!< Maximum permitted output file size in bytes */
    bool (*cancelled)(void *ctx); /*!< Optional cancellation probe polled during encoding; NULL if unused */
    void *ctx;                    /*!< User context passed to cancelled */
} claw_png_config_t;

/**
 * @brief Stream a lossless 8-bit RGB PNG file using stored DEFLATE blocks
 *
 *        Opens config->path exclusively (failing if it already exists) and removes any partial
 *        output file on error or cancellation.
 *
 * @param[in]  config  PNG encoding configuration
 * @param[out] bytes   Total PNG file size written in bytes, set to 0 on entry
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, bytes, path, pixels, or row_buffer is NULL, or dimensions/format/stride/row_capacity are invalid
 *       - ESP_ERR_INVALID_SIZE   Encoded PNG size exceeds config->max_bytes or SIZE_MAX
 *       - ESP_ERR_INVALID_STATE  Destination file already exists
 *       - ESP_ERR_NOT_FINISHED   Encoding was cancelled by config->cancelled()
 *       - ESP_FAIL               File open, write, flush, sync, or close failed
 */
esp_err_t claw_png_write(const claw_png_config_t *config, size_t *bytes);

#ifdef __cplusplus
}
#endif
