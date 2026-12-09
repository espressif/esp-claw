/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_transform.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "image_transform";

static size_t lua_image_transform_bpp(lua_image_format_t format)
{
    bool supported = format == LUA_IMAGE_FORMAT_GRAY8 || format == LUA_IMAGE_FORMAT_RGB565LE;
    return supported ? lua_image_format_bytes_per_pixel(format) : 0;
}

/* Map output pixel (ox, oy) backward through output flips and clockwise rotation into src linear index. */
static ptrdiff_t lua_image_transform_index(const lua_image_rect_t *rect, int stride, int angle,
                                           bool flip_x, bool flip_y, int out_w, int out_h, int ox, int oy)
{
    int rx = flip_x ? (out_w - 1 - ox) : ox;
    int ry = flip_y ? (out_h - 1 - oy) : oy;
    int sx;
    int sy;

    switch (angle) {
    case 90:
        sx = ry;
        sy = rect->height - 1 - rx;
        break;
    case 180:
        sx = rect->width - 1 - rx;
        sy = rect->height - 1 - ry;
        break;
    case 270:
        sx = rect->width - 1 - ry;
        sy = rx;
        break;
    default:
        sx = rx;
        sy = ry;
        break;
    }
    return (ptrdiff_t)(rect->y + sy) * stride + rect->x + sx;
}

esp_err_t lua_image_transform_view(lua_State *L, const lua_image_view_t *src, const lua_image_rect_t *rect,
                                   int angle, bool flip_x, bool flip_y, lua_image_view_t *out)
{
    if (src == NULL || rect == NULL || out == NULL || src->data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    size_t bpp = lua_image_transform_bpp(src->format);
    if (bpp == 0) {
        ESP_LOGE(TAG, "transform only supports GRAY8 / RGB565LE, got %s", lua_image_format_name(src->format));
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (angle != 0 && angle != 90 && angle != 180 && angle != 270) {
        return ESP_ERR_INVALID_ARG;
    }
    if (src->width <= 0 || src->height <= 0 || rect->x < 0 || rect->y < 0 || rect->width <= 0 || rect->height <= 0 ||
            rect->x > src->width - rect->width || rect->y > src->height - rect->height) {
        ESP_LOGE(TAG, "transform rect %d,%d %dx%d outside %dx%d", rect->x, rect->y, rect->width, rect->height, src->width, src->height);
        return ESP_ERR_INVALID_SIZE;
    }
    if ((size_t)src->width > SIZE_MAX / (size_t)src->height / bpp || src->bytes < (size_t)src->width * (size_t)src->height * bpp) {
        ESP_LOGE(TAG, "transform source buffer too small: %u bytes for %dx%d", (unsigned)src->bytes, src->width, src->height);
        return ESP_ERR_INVALID_SIZE;
    }

    bool swap = angle == 90 || angle == 270;
    int out_width = swap ? rect->height : rect->width;
    int out_height = swap ? rect->width : rect->height;
    size_t row_bytes = (size_t)out_width * bpp;
    size_t output_bytes = row_bytes * (size_t)out_height;
    uint8_t *buffer = lua_image_alloc_pixels(L, output_bytes);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "transform output alloc failed: %u bytes", (unsigned)output_bytes);
        return ESP_ERR_NO_MEM;
    }

    for (int oy = 0; oy < out_height; oy++) {
        ptrdiff_t index = lua_image_transform_index(rect, src->width, angle, flip_x, flip_y, out_width, out_height, 0, oy);
        ptrdiff_t step = out_width > 1 ?
                         lua_image_transform_index(rect, src->width, angle, flip_x, flip_y, out_width, out_height, 1, oy) - index : 1;
        uint8_t *row = buffer + (size_t)oy * row_bytes;

        if (step == 1) {
            memcpy(row, src->data + (size_t)index * bpp, row_bytes);
        } else if (bpp == 1) {
            for (int ox = 0; ox < out_width; ox++, index += step) {
                row[ox] = src->data[index];
            }
        } else {
            const uint16_t *pixels = (const uint16_t *)src->data;
            uint16_t *dst = (uint16_t *)row;
            for (int ox = 0; ox < out_width; ox++, index += step) {
                dst[ox] = pixels[index];
            }
        }
    }

    out->data = buffer;
    out->bytes = output_bytes;
    out->width = out_width;
    out->height = out_height;
    out->format = src->format;
    out->owned = true;
    strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
    return ESP_OK;
}
