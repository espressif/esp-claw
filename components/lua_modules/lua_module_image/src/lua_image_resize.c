/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_resize.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "lua_image_ppa.h"

#define LUA_IMAGE_RESIZE_MAX_PIXELS (1920U * 1080U)

static const char *TAG = "image_resize";

static size_t lua_image_resize_bpp(lua_image_format_t format)
{
    bool supported = format == LUA_IMAGE_FORMAT_GRAY8 || format == LUA_IMAGE_FORMAT_RGB565LE;
    return supported ? lua_image_format_bytes_per_pixel(format) : 0;
}

static inline int clamp_int(int v, int lo, int hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static esp_err_t lua_image_resize_alloc(lua_State *L, size_t bytes, uint8_t **out)
{
    *out = lua_image_alloc_pixels(L, bytes);
    if (*out == NULL) {
        ESP_LOGE(TAG, "resize output alloc failed: %u bytes", (unsigned)bytes);
        return ESP_ERR_NO_MEM;
    }
    memset(*out, 0, bytes);
    return ESP_OK;
}

static void resize_gray8_nearest(const uint8_t *src, int src_stride, const lua_image_rect_t *rect,
                                 uint8_t *dst, int dw, int dh)
{
    /* Top-left mapping with Q16 fixed-point step inside the crop rectangle. */
    uint32_t x_step = (uint32_t)(((uint64_t)rect->width << 16) / (uint32_t)dw);
    uint32_t y_step = (uint32_t)(((uint64_t)rect->height << 16) / (uint32_t)dh);

    for (int y = 0; y < dh; y++) {
        uint32_t sy_q16 = (uint32_t)y * y_step;
        int sy = rect->y + clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1);
        const uint8_t *src_row = src + (size_t)sy * (size_t)src_stride;
        uint8_t *dst_row = dst + (size_t)y * (size_t)dw;
        uint32_t sx_q16 = 0;

        for (int x = 0; x < dw; x++) {
            int sx = rect->x + clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1);
            dst_row[x] = src_row[sx];
            sx_q16 += x_step;
        }
    }
}

static void resize_gray8_bilinear(const uint8_t *src, int src_stride, const lua_image_rect_t *rect,
                                  uint8_t *dst, int dw, int dh)
{
    uint32_t x_step = (uint32_t)(((uint64_t)rect->width << 16) / (uint32_t)dw);
    uint32_t y_step = (uint32_t)(((uint64_t)rect->height << 16) / (uint32_t)dh);

    for (int y = 0; y < dh; y++) {
        uint32_t sy_q16 = (uint32_t)y * y_step;
        int cy0 = clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1);
        int cy1 = clamp_int(cy0 + 1, 0, rect->height - 1);
        uint32_t fy = sy_q16 & 0xFFFF;
        uint32_t inv_fy = 0x10000 - fy;
        const uint8_t *row0 = src + (size_t)(rect->y + cy0) * (size_t)src_stride;
        const uint8_t *row1 = src + (size_t)(rect->y + cy1) * (size_t)src_stride;
        uint8_t *dst_row = dst + (size_t)y * (size_t)dw;
        uint32_t sx_q16 = 0;

        for (int x = 0; x < dw; x++) {
            int cx0 = clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1);
            int cx1 = clamp_int(cx0 + 1, 0, rect->width - 1);
            uint32_t fx = sx_q16 & 0xFFFF;
            uint32_t inv_fx = 0x10000 - fx;
            /* Two-step blend: horizontal first, then vertical, all in Q16. */
            uint32_t top = (row0[rect->x + cx0] * inv_fx + row0[rect->x + cx1] * fx) >> 16;
            uint32_t bot = (row1[rect->x + cx0] * inv_fx + row1[rect->x + cx1] * fx) >> 16;
            dst_row[x] = (uint8_t)((top * inv_fy + bot * fy) >> 16);
            sx_q16 += x_step;
        }
    }
}

static inline void rgb565_unpack(uint16_t px, uint8_t *r, uint8_t *g, uint8_t *b)
{
    /* Expand to 8-bit by replicating high bits into the gap; matches the
     * inverse used in lua_image_convert.c. */
    uint16_t rr = (px >> 11) & 0x1f;
    uint16_t gg = (px >> 5) & 0x3f;
    uint16_t bb = px & 0x1f;

    *r = (uint8_t)((rr << 3) | (rr >> 2));
    *g = (uint8_t)((gg << 2) | (gg >> 4));
    *b = (uint8_t)((bb << 3) | (bb >> 2));
}

static inline uint16_t rgb888_pack_565(uint32_t r, uint32_t g, uint32_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3));
}

static inline uint16_t rgb565_bilinear_sample(const uint16_t *src16, int src_stride, const lua_image_rect_t *rect,
                                              uint32_t sx_q16, uint32_t sy_q16)
{
    int cx0 = clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1);
    int cx1 = clamp_int(cx0 + 1, 0, rect->width - 1);
    int cy0 = clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1);
    int cy1 = clamp_int(cy0 + 1, 0, rect->height - 1);
    uint32_t fx = sx_q16 & 0xFFFF;
    uint32_t fy = sy_q16 & 0xFFFF;
    uint32_t inv_fx = 0x10000 - fx;
    uint32_t inv_fy = 0x10000 - fy;
    const uint16_t *row0 = src16 + (size_t)(rect->y + cy0) * (size_t)src_stride;
    const uint16_t *row1 = src16 + (size_t)(rect->y + cy1) * (size_t)src_stride;
    uint8_t r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;

    rgb565_unpack(row0[rect->x + cx0], &r00, &g00, &b00);
    rgb565_unpack(row0[rect->x + cx1], &r01, &g01, &b01);
    rgb565_unpack(row1[rect->x + cx0], &r10, &g10, &b10);
    rgb565_unpack(row1[rect->x + cx1], &r11, &g11, &b11);

    uint32_t top_r = ((uint32_t)r00 * inv_fx + (uint32_t)r01 * fx) >> 16;
    uint32_t top_g = ((uint32_t)g00 * inv_fx + (uint32_t)g01 * fx) >> 16;
    uint32_t top_b = ((uint32_t)b00 * inv_fx + (uint32_t)b01 * fx) >> 16;
    uint32_t bot_r = ((uint32_t)r10 * inv_fx + (uint32_t)r11 * fx) >> 16;
    uint32_t bot_g = ((uint32_t)g10 * inv_fx + (uint32_t)g11 * fx) >> 16;
    uint32_t bot_b = ((uint32_t)b10 * inv_fx + (uint32_t)b11 * fx) >> 16;
    uint32_t r = (top_r * inv_fy + bot_r * fy) >> 16;
    uint32_t g = (top_g * inv_fy + bot_g * fy) >> 16;
    uint32_t b = (top_b * inv_fy + bot_b * fy) >> 16;

    return rgb888_pack_565(r, g, b);
}

static inline uint8_t gray8_bilinear_sample(const uint8_t *src, int src_stride, const lua_image_rect_t *rect,
                                            uint32_t sx_q16, uint32_t sy_q16)
{
    int cx0 = clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1);
    int cx1 = clamp_int(cx0 + 1, 0, rect->width - 1);
    int cy0 = clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1);
    int cy1 = clamp_int(cy0 + 1, 0, rect->height - 1);
    uint32_t fx = sx_q16 & 0xFFFF;
    uint32_t fy = sy_q16 & 0xFFFF;
    uint32_t inv_fx = 0x10000 - fx;
    uint32_t inv_fy = 0x10000 - fy;
    const uint8_t *row0 = src + (size_t)(rect->y + cy0) * (size_t)src_stride;
    const uint8_t *row1 = src + (size_t)(rect->y + cy1) * (size_t)src_stride;
    uint32_t top = (row0[rect->x + cx0] * inv_fx + row0[rect->x + cx1] * fx) >> 16;
    uint32_t bot = (row1[rect->x + cx0] * inv_fx + row1[rect->x + cx1] * fx) >> 16;

    return (uint8_t)((top * inv_fy + bot * fy) >> 16);
}

static void resize_rgb565_nearest(const uint8_t *src, int src_stride, const lua_image_rect_t *rect,
                                  uint8_t *dst, int dw, int dh)
{
    const uint16_t *src16 = (const uint16_t *)src;
    uint16_t *dst16 = (uint16_t *)dst;
    uint32_t x_step = (uint32_t)(((uint64_t)rect->width << 16) / (uint32_t)dw);
    uint32_t y_step = (uint32_t)(((uint64_t)rect->height << 16) / (uint32_t)dh);

    for (int y = 0; y < dh; y++) {
        uint32_t sy_q16 = (uint32_t)y * y_step;
        int sy = rect->y + clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1);
        const uint16_t *src_row = src16 + (size_t)sy * (size_t)src_stride;
        uint16_t *dst_row = dst16 + (size_t)y * (size_t)dw;
        uint32_t sx_q16 = 0;

        for (int x = 0; x < dw; x++) {
            int sx = rect->x + clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1);
            dst_row[x] = src_row[sx];
            sx_q16 += x_step;
        }
    }
}

static void resize_rgb565_bilinear(const uint8_t *src, int src_stride, const lua_image_rect_t *rect,
                                   uint8_t *dst, int dw, int dh)
{
    const uint16_t *src16 = (const uint16_t *)src;
    uint16_t *dst16 = (uint16_t *)dst;
    uint32_t x_step = (uint32_t)(((uint64_t)rect->width << 16) / (uint32_t)dw);
    uint32_t y_step = (uint32_t)(((uint64_t)rect->height << 16) / (uint32_t)dh);

    for (int y = 0; y < dh; y++) {
        uint32_t sy_q16 = (uint32_t)y * y_step;
        int cy0 = clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1);
        int cy1 = clamp_int(cy0 + 1, 0, rect->height - 1);
        uint32_t fy = sy_q16 & 0xFFFF;
        uint32_t inv_fy = 0x10000 - fy;
        const uint16_t *row0 = src16 + (size_t)(rect->y + cy0) * (size_t)src_stride;
        const uint16_t *row1 = src16 + (size_t)(rect->y + cy1) * (size_t)src_stride;
        uint16_t *dst_row = dst16 + (size_t)y * (size_t)dw;
        uint32_t sx_q16 = 0;

        for (int x = 0; x < dw; x++) {
            int cx0 = clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1);
            int cx1 = clamp_int(cx0 + 1, 0, rect->width - 1);
            uint32_t fx = sx_q16 & 0xFFFF;
            uint32_t inv_fx = 0x10000 - fx;
            uint8_t r00, g00, b00, r01, g01, b01, r10, g10, b10, r11, g11, b11;

            rgb565_unpack(row0[rect->x + cx0], &r00, &g00, &b00);
            rgb565_unpack(row0[rect->x + cx1], &r01, &g01, &b01);
            rgb565_unpack(row1[rect->x + cx0], &r10, &g10, &b10);
            rgb565_unpack(row1[rect->x + cx1], &r11, &g11, &b11);

            uint32_t top_r = ((uint32_t)r00 * inv_fx + (uint32_t)r01 * fx) >> 16;
            uint32_t top_g = ((uint32_t)g00 * inv_fx + (uint32_t)g01 * fx) >> 16;
            uint32_t top_b = ((uint32_t)b00 * inv_fx + (uint32_t)b01 * fx) >> 16;
            uint32_t bot_r = ((uint32_t)r10 * inv_fx + (uint32_t)r11 * fx) >> 16;
            uint32_t bot_g = ((uint32_t)g10 * inv_fx + (uint32_t)g11 * fx) >> 16;
            uint32_t bot_b = ((uint32_t)b10 * inv_fx + (uint32_t)b11 * fx) >> 16;
            uint32_t r = (top_r * inv_fy + bot_r * fy) >> 16;
            uint32_t g = (top_g * inv_fy + bot_g * fy) >> 16;
            uint32_t b = (top_b * inv_fy + bot_b * fy) >> 16;

            dst_row[x] = rgb888_pack_565(r, g, b);
            sx_q16 += x_step;
        }
    }
}

/* Single-pass resize + clockwise rotation + output mirror without an intermediate frame. */
static void resize_oriented(const lua_image_view_t *src, const lua_image_rect_t *rect,
                            uint8_t *dst, int dst_w, int dst_h, int angle, bool flip_x, bool flip_y,
                            lua_image_resize_filter_t filter)
{
    bool swap = angle == 90 || angle == 270;
    int scaled_w = swap ? dst_h : dst_w;
    int scaled_h = swap ? dst_w : dst_h;
    uint32_t x_step = (uint32_t)(((uint64_t)rect->width << 16) / (uint32_t)scaled_w);
    uint32_t y_step = (uint32_t)(((uint64_t)rect->height << 16) / (uint32_t)scaled_h);
    const uint16_t *src16 = (const uint16_t *)src->data;
    uint16_t *dst16 = (uint16_t *)dst;

    for (int oy = 0; oy < dst_h; oy++) {
        int ry = flip_y ? (dst_h - 1 - oy) : oy;
        for (int ox = 0; ox < dst_w; ox++) {
            int rx = flip_x ? (dst_w - 1 - ox) : ox;
            int ux;
            int uy;

            if (angle == 90) {
                ux = ry;
                uy = scaled_h - 1 - rx;
            } else if (angle == 180) {
                ux = scaled_w - 1 - rx;
                uy = scaled_h - 1 - ry;
            } else if (angle == 270) {
                ux = scaled_w - 1 - ry;
                uy = rx;
            } else {
                ux = rx;
                uy = ry;
            }

            uint32_t sx_q16 = (uint32_t)ux * x_step;
            uint32_t sy_q16 = (uint32_t)uy * y_step;
            if (src->format == LUA_IMAGE_FORMAT_GRAY8) {
                uint8_t px = filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR ?
                             gray8_bilinear_sample(src->data, src->width, rect, sx_q16, sy_q16) :
                             src->data[(size_t)(rect->y + clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1)) *
                                       (size_t)src->width +
                                       (size_t)(rect->x + clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1))];
                dst[(size_t)oy * (size_t)dst_w + (size_t)ox] = px;
            } else {
                uint16_t px = filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR ?
                              rgb565_bilinear_sample(src16, src->width, rect, sx_q16, sy_q16) :
                              src16[(size_t)(rect->y + clamp_int((int)(sy_q16 >> 16), 0, rect->height - 1)) *
                                    (size_t)src->width +
                                    (size_t)(rect->x + clamp_int((int)(sx_q16 >> 16), 0, rect->width - 1))];
                dst16[(size_t)oy * (size_t)dst_w + (size_t)ox] = px;
            }
        }
    }
}

esp_err_t lua_image_resize_rect_view(lua_State *L, const lua_image_view_t *src, const lua_image_rect_t *rect,
                                     int dst_width, int dst_height, int angle, bool flip_x, bool flip_y,
                                     lua_image_resize_filter_t filter, lua_image_view_t *out)
{
    size_t bpp;
    size_t pixel_count;
    size_t output_bytes;
    uint8_t *buffer = NULL;
    esp_err_t err;

    if (src == NULL || rect == NULL || out == NULL || src->data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (angle != 0 && angle != 90 && angle != 180 && angle != 270) {
        return ESP_ERR_INVALID_ARG;
    }
    if (src->width <= 0 || src->height <= 0 || dst_width <= 0 || dst_height <= 0 ||
            rect->x < 0 || rect->y < 0 || rect->width <= 0 || rect->height <= 0 ||
            rect->x > src->width - rect->width || rect->y > src->height - rect->height) {
        ESP_LOGE(TAG, "invalid resize dims: %dx%d rect %d,%d %dx%d -> %dx%d",
                 src->width, src->height, rect->x, rect->y, rect->width, rect->height, dst_width, dst_height);
        return ESP_ERR_INVALID_SIZE;
    }
    if ((size_t)dst_width > LUA_IMAGE_RESIZE_MAX_PIXELS / (size_t)dst_height) {
        ESP_LOGE(TAG, "resize destination exceeds pixel limit: %dx%d", dst_width, dst_height);
        return ESP_ERR_INVALID_SIZE;
    }

    bpp = lua_image_resize_bpp(src->format);
    if (bpp == 0) {
        ESP_LOGE(TAG, "resize only supports GRAY8 / RGB565LE, got %s", lua_image_format_name(src->format));
        return ESP_ERR_NOT_SUPPORTED;
    }

    pixel_count = (size_t)src->width * (size_t)src->height;
    if ((size_t)src->width > SIZE_MAX / (size_t)src->height / bpp || src->bytes < pixel_count * bpp) {
        ESP_LOGE(TAG, "resize source buffer too small: %u < %u", (unsigned)src->bytes, (unsigned)(pixel_count * bpp));
        return ESP_ERR_INVALID_SIZE;
    }

    output_bytes = (size_t)dst_width * (size_t)dst_height * bpp;
    err = lua_image_resize_alloc(L, output_bytes, &buffer);
    if (err != ESP_OK) {
        return err;
    }

    if (angle == 0 && !flip_x && !flip_y) {
        if (src->format == LUA_IMAGE_FORMAT_GRAY8) {
            if (filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR) {
                resize_gray8_bilinear(src->data, src->width, rect, buffer, dst_width, dst_height);
            } else {
                resize_gray8_nearest(src->data, src->width, rect, buffer, dst_width, dst_height);
            }
        } else {
            if (filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR) {
                resize_rgb565_bilinear(src->data, src->width, rect, buffer, dst_width, dst_height);
            } else {
                resize_rgb565_nearest(src->data, src->width, rect, buffer, dst_width, dst_height);
            }
        }
    } else {
        resize_oriented(src, rect, buffer, dst_width, dst_height, angle, flip_x, flip_y, filter);
    }

    out->data = buffer;
    out->bytes = output_bytes;
    out->width = dst_width;
    out->height = dst_height;
    out->format = src->format;
    out->owned = true;
    strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
    return ESP_OK;
}

esp_err_t lua_image_resize_view(lua_State *L, const lua_image_view_t *src,
                                int dst_width,
                                int dst_height,
                                lua_image_resize_filter_t filter,
                                lua_image_view_t *out)
{
    if (src == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const lua_image_rect_t rect = {.width = src->width, .height = src->height};
    return lua_image_resize_rect_view(L, src, &rect, dst_width, dst_height, 0, false, false, filter, out);
}
