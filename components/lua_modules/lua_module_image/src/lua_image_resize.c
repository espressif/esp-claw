/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_resize.h"

#include "lua_image_convert.h"

#define WEIGHT_ONE (1U << 16)
#define WEIGHT_HALF (WEIGHT_ONE / 2)

typedef struct {
    uint32_t w00;
    uint32_t w10;
    uint32_t w01;
    uint32_t w11;
} sample_weights_t;

static inline uint32_t weighted_sum(const sample_weights_t *w, uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return w->w00 * a + w->w10 * b + w->w01 * c + w->w11 * d;
}

static inline uint8_t rounded_channel(uint32_t sum)
{
    return (uint8_t)((sum + WEIGHT_HALF) / WEIGHT_ONE);
}

static inline uint16_t read_rgb565(const uint8_t *pixel, bool big_endian)
{
    return big_endian ? (uint16_t)((pixel[0] << 8) | pixel[1]) : (uint16_t)((pixel[1] << 8) | pixel[0]);
}

static inline uint8_t expand_channel(uint16_t pixel, unsigned shift, unsigned bits)
{
    unsigned channel = (pixel >> shift) & ((1U << bits) - 1);
    return (uint8_t)((channel << (8 - bits)) | (channel >> (2 * bits - 8)));
}

/* Keep the channel shifts constant even when the firmware is built with -Os. */
static inline __attribute__((always_inline)) uint8_t blend_rgb565_channel(const sample_weights_t *w, uint16_t a, uint16_t b,
                                                                          uint16_t c, uint16_t d, unsigned shift, unsigned bits)
{
    return rounded_channel(weighted_sum(w, expand_channel(a, shift, bits), expand_channel(b, shift, bits),
                                        expand_channel(c, shift, bits), expand_channel(d, shift, bits)));
}

static inline sample_weights_t sample_weights(uint16_t fx, uint16_t fy)
{
    /* Round only the cross term so the four Q16 weights always sum to one. */
    uint32_t cross = ((uint32_t)fx * fy + WEIGHT_HALF) / WEIGHT_ONE;
    return (sample_weights_t) {
        .w00 = WEIGHT_ONE - fx - (fy - cross),
        .w10 = fx - cross,
        .w01 = fy - cross,
        .w11 = cross,
    };
}

void lua_image_resize_rgb565_span(uint16_t *dst, const uint16_t *row, int count, int width, size_t stride,
                                  size_t dy, uint32_t sx, uint32_t step, uint16_t fy)
{
    for (int i = 0; i < count; i++, sx += step) {
        int x = (int)(sx >> 16);
        const uint16_t *p = row + x * stride;
        size_t dx = x + 1 < width ? stride : 0;
        sample_weights_t w = sample_weights((uint16_t)sx, fy);
        uint16_t a = p[0], b = p[dx], c = p[dy], d = p[dy + dx];
        uint8_t r = blend_rgb565_channel(&w, a, b, c, d, 11, 5);
        uint8_t g = blend_rgb565_channel(&w, a, b, c, d, 5, 6);
        uint8_t blue = blend_rgb565_channel(&w, a, b, c, d, 0, 5);
        dst[i] = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (blue >> 3));
    }
}

void lua_image_bilinear_sample(const uint8_t *src, size_t dx, size_t dy, uint16_t fx, uint16_t fy,
                               lua_image_format_t format, uint8_t rgba[4])
{
    sample_weights_t w = sample_weights(fx, fy);
    rgba[3] = UINT8_MAX;
    if (format == LUA_IMAGE_FORMAT_GRAY8) {
        uint8_t gray = rounded_channel(weighted_sum(&w, src[0], src[dx], src[dy], src[dx + dy]));
        rgba[0] = gray;
        rgba[1] = gray;
        rgba[2] = gray;
        return;
    }
    if (format == LUA_IMAGE_FORMAT_RGB565LE || format == LUA_IMAGE_FORMAT_RGB565BE) {
        /* Read each packed sample once, including unaligned input. */
        bool be = format == LUA_IMAGE_FORMAT_RGB565BE;
        uint16_t a = read_rgb565(src, be);
        uint16_t b = read_rgb565(src + dx, be);
        uint16_t c = read_rgb565(src + dy, be);
        uint16_t d = read_rgb565(src + dx + dy, be);
        rgba[0] = blend_rgb565_channel(&w, a, b, c, d, 11, 5);
        rgba[1] = blend_rgb565_channel(&w, a, b, c, d, 5, 6);
        rgba[2] = blend_rgb565_channel(&w, a, b, c, d, 0, 5);
        return;
    }

    uint8_t a[4], b[4], c[4], d[4];
    lua_image_unpack_pixel(src, format, a);
    lua_image_unpack_pixel(src + dx, format, b);
    lua_image_unpack_pixel(src + dy, format, c);
    lua_image_unpack_pixel(src + dx + dy, format, d);
    if (format == LUA_IMAGE_FORMAT_RGBA8888 && (a[3] & b[3] & c[3] & d[3]) != UINT8_MAX) {
        /* Fold alpha into each weight. Even 255 * 255 * 65536 plus rounding fits in uint32_t. */
        w.w00 *= a[3];
        w.w10 *= b[3];
        w.w01 *= c[3];
        w.w11 *= d[3];
        uint32_t alpha = w.w00 + w.w10 + w.w01 + w.w11;
        rgba[3] = rounded_channel(alpha);
        for (int i = 0; i < 3; i++) {
            uint32_t sum = weighted_sum(&w, a[i], b[i], c[i], d[i]);
            rgba[i] = alpha ? (uint8_t)((sum + alpha / 2) / alpha) : 0;
        }
        return;
    }
    for (int i = 0; i < 3; i++) {
        rgba[i] = rounded_channel(weighted_sum(&w, a[i], b[i], c[i], d[i]));
    }
}
