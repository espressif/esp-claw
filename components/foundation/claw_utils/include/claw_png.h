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

typedef enum {
    CLAW_PNG_RGB565LE,
    CLAW_PNG_RGB888,
    CLAW_PNG_BGR888,
    CLAW_PNG_RGB565BE,
    CLAW_PNG_GRAY8,
} claw_png_format_t;
typedef struct {
    const char *path; // Exclusive destination; caller validates filesystem authority.
    const uint8_t *pixels;
    uint32_t width, height;
    size_t stride;
    claw_png_format_t format;
    uint8_t *row_buffer; // Caller-owned scratch, at least width * 3 + 6 bytes.
    size_t row_capacity;
    size_t max_bytes;
    bool (*cancelled)(void *ctx);
    void *ctx;
} claw_png_config_t;

// Stream a lossless RGB PNG with stored DEFLATE blocks. Failure removes partial output.
esp_err_t claw_png_write(const claw_png_config_t *config, size_t *bytes);
