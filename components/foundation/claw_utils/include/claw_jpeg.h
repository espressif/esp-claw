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
 * @brief Input pixel format accepted by claw_jpeg_write()
 */
typedef enum {
    CLAW_JPEG_RGB565LE, /*!< 16-bit RGB565, little-endian */
    CLAW_JPEG_RGB888,   /*!< 24-bit RGB888 */
    CLAW_JPEG_BGR888,   /*!< 24-bit BGR888 */
    CLAW_JPEG_RGB565BE, /*!< 16-bit RGB565, big-endian */
    CLAW_JPEG_GRAY8,    /*!< 8-bit grayscale */
    CLAW_JPEG_YUYV,     /*!< 16-bit YUYV 4:2:2 (requires even width) */
    CLAW_JPEG_UYVY,     /*!< 16-bit UYVY 4:2:2 (requires even width) */
    CLAW_JPEG_RGBA8888, /*!< Straight RGBA bytes composited onto background */
} claw_jpeg_format_t;

/**
 * @brief Configuration for streaming a baseline JPEG file
 */
typedef struct {
    const char *path;             /*!< Exclusive destination file path; caller validates filesystem authority */
    const uint8_t *pixels;        /*!< Source pixel buffer */
    uint32_t width, height;       /*!< Image width and height in pixels (1 to 65535) */
    size_t stride;                /*!< Source row stride in bytes */
    claw_jpeg_format_t format;    /*!< Pixel format of pixels */
    uint8_t quality;              /*!< Quality from 1 (smallest) to 100 (best), IJG scaling */
    uint32_t background;          /*!< Opaque 0xRRGGBB matte for RGBA input */
    uint8_t *work_buffer;         /*!< Caller-owned scratch buffer of at least claw_jpeg_work_bytes(width) bytes */
    size_t work_capacity;         /*!< Size of work_buffer in bytes */
    size_t max_bytes;             /*!< Maximum permitted output file size in bytes */
    bool (*cancelled)(void *ctx); /*!< Optional cancellation probe polled during encoding; NULL if unused */
    void *ctx;                    /*!< User context passed to cancelled */
} claw_jpeg_config_t;

/**
 * @brief Scratch bytes claw_jpeg_write() needs for an image of the given width
 *
 * @param[in] width  Image width in pixels
 *
 * @return Required work_buffer size in bytes, or 0 if width is out of range
 */
size_t claw_jpeg_work_bytes(uint32_t width);

/**
 * @brief Stream a baseline 4:2:0 JPEG file with the standard quantization and Huffman tables
 *
 *        Encodes one row of 16x16 macroblocks at a time straight to the file, so memory stays
 *        proportional to the width. Opens config->path exclusively (failing if it already exists)
 *        and removes any partial output file on error, size overflow, or cancellation.
 *
 * @param[in]  config  JPEG encoding configuration
 * @param[out] bytes   Total JPEG file size written in bytes, set to 0 on entry
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, bytes, path, pixels, or work_buffer is NULL, or dimensions/format/stride/quality/work_capacity are invalid
 *       - ESP_ERR_INVALID_SIZE   Encoded JPEG size exceeds config->max_bytes
 *       - ESP_ERR_INVALID_STATE  Destination file already exists
 *       - ESP_ERR_NOT_FINISHED   Encoding was cancelled by config->cancelled()
 *       - ESP_FAIL               File open, write, flush, sync, or close failed
 */
esp_err_t claw_jpeg_write(const claw_jpeg_config_t *config, size_t *bytes);

#ifdef __cplusplus
}
#endif
