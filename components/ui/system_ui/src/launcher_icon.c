/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "launcher_icon.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#define SYSTEM_UI_LAUNCHER_ICON_BORDER_R5 17U /* #8EA4BC */
#define SYSTEM_UI_LAUNCHER_ICON_BORDER_G6 41U
#define SYSTEM_UI_LAUNCHER_ICON_BORDER_B5 23U
#define SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_NUM 61U /* ~24% border blend */
#define SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_DEN 256U

static uint16_t blend_rgb565_border(uint16_t px)
{
    uint32_t keep = SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_DEN - SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_NUM;
    uint32_t r = (((px >> 11) & 0x1FU) * keep + SYSTEM_UI_LAUNCHER_ICON_BORDER_R5 * SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_NUM + 128U) >> 8;
    uint32_t g = (((px >> 5) & 0x3FU) * keep + SYSTEM_UI_LAUNCHER_ICON_BORDER_G6 * SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_NUM + 128U) >> 8;
    uint32_t b = ((px & 0x1FU) * keep + SYSTEM_UI_LAUNCHER_ICON_BORDER_B5 * SYSTEM_UI_LAUNCHER_ICON_BORDER_MIX_NUM + 128U) >> 8;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void system_ui_launcher_bake_rounded_icon_rgb565a8(const uint16_t *src_rgb565,
                                                   uint16_t side,
                                                   uint16_t corner_radius,
                                                   uint8_t *dst_rgb565a8)
{
    if (!src_rgb565 || !dst_rgb565a8 || side == 0) {
        return;
    }
    size_t pixel_count = (size_t)side * (size_t)side;
    size_t color_bytes = pixel_count * sizeof(uint16_t);
    uint16_t *dst_px = (uint16_t *)dst_rgb565a8;
    uint8_t *dst_alpha = dst_rgb565a8 + color_bytes;

    if (src_rgb565 != dst_px) {
        memmove(dst_px, src_rgb565, color_bytes);
    }

    if (corner_radius == 0) {
        memset(dst_alpha, 0xFF, pixel_count);
        for (uint16_t y = 0; y < side; y++) {
            for (uint16_t x = 0; x < side; x++) {
                if (x == 0 || y == 0 || x == side - 1 || y == side - 1) {
                    size_t idx = (size_t)y * side + x;
                    dst_px[idx] = blend_rgb565_border(dst_px[idx]);
                }
            }
        }
        return;
    }

    uint16_t max_r = (uint16_t)(side / 2U);
    float r = (float)(corner_radius < max_r ? corner_radius : max_r);
    float half = (float)side * 0.5f;
    float inner_half = half - r;

    for (uint16_t y = 0; y < side; y++) {
        float py = fabsf(((float)y + 0.5f) - half) - inner_half;
        float oy = py > 0.0f ? py : 0.0f;
        for (uint16_t x = 0; x < side; x++) {
            float px = fabsf(((float)x + 0.5f) - half) - inner_half;
            float ox = px > 0.0f ? px : 0.0f;
            float inside = px > py ? px : py;
            float dist = sqrtf(ox * ox + oy * oy) + (inside < 0.0f ? inside : 0.0f) - r;
            size_t idx = (size_t)y * side + x;

            if (dist >= 0.5f) {
                dst_px[idx] = 0;
                dst_alpha[idx] = 0;
            } else if (dist <= -0.5f) {
                dst_alpha[idx] = 255;
                if (dist > -1.5f) {
                    dst_px[idx] = blend_rgb565_border(dst_px[idx]);
                }
            } else {
                long a = lroundf((0.5f - dist) * 255.0f);
                if (a < 0) {
                    a = 0;
                } else if (a > 255) {
                    a = 255;
                }
                dst_alpha[idx] = (uint8_t)a;
                dst_px[idx] = blend_rgb565_border(dst_px[idx]);
            }
        }
    }
}

#if !CONFIG_IDF_TARGET_LINUX

#include <limits.h>

#include "esp_check.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "system_ui_private.h"

#define SYSTEM_UI_LAUNCHER_MAX_ICON_DIM 128

static void scale_rgb565_box(const uint16_t *src_pixels, uint16_t src_w, uint16_t src_h,
                             uint16_t *dst_pixels, uint16_t dst_w, uint16_t dst_h)
{
    for (uint16_t y = 0; y < dst_h; y++) {
        uint32_t y0 = ((uint32_t)y * src_h) / dst_h;
        uint32_t y1 = ((uint32_t)(y + 1) * src_h + dst_h - 1) / dst_h;
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        if (y1 > src_h) {
            y1 = src_h;
        }
        for (uint16_t x = 0; x < dst_w; x++) {
            uint32_t x0 = ((uint32_t)x * src_w) / dst_w;
            uint32_t x1 = ((uint32_t)(x + 1) * src_w + dst_w - 1) / dst_w;
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            if (x1 > src_w) {
                x1 = src_w;
            }
            uint32_t r_sum = 0;
            uint32_t g_sum = 0;
            uint32_t b_sum = 0;
            uint32_t count = (y1 - y0) * (x1 - x0);
            for (uint32_t sy = y0; sy < y1; sy++) {
                const uint16_t *row = src_pixels + (size_t)sy * src_w;
                for (uint32_t sx = x0; sx < x1; sx++) {
                    uint16_t px = row[sx];
                    r_sum += (px >> 11) & 0x1FU;
                    g_sum += (px >> 5) & 0x3FU;
                    b_sum += px & 0x1FU;
                }
            }
            uint32_t half = count / 2;
            uint32_t r = (r_sum + half) / count;
            uint32_t g = (g_sum + half) / count;
            uint32_t b = (b_sum + half) / count;
            dst_pixels[(size_t)y * dst_w + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

static void scale_rgb565_bilinear(const uint16_t *src_pixels, uint16_t src_w, uint16_t src_h,
                                  uint16_t *dst_pixels, uint16_t dst_w, uint16_t dst_h)
{
    for (uint16_t y = 0; y < dst_h; y++) {
        uint32_t gy = (dst_h > 1 && src_h > 1)
                      ? (uint32_t)(((uint64_t)y * (src_h - 1) * 256U) / (dst_h - 1))
                      : 0;
        uint32_t y0 = gy >> 8;
        uint32_t fy = gy & 0xFFU;
        uint32_t y1 = (y0 + 1 < src_h) ? (y0 + 1) : y0;
        for (uint16_t x = 0; x < dst_w; x++) {
            uint32_t gx = (dst_w > 1 && src_w > 1)
                          ? (uint32_t)(((uint64_t)x * (src_w - 1) * 256U) / (dst_w - 1))
                          : 0;
            uint32_t x0 = gx >> 8;
            uint32_t fx = gx & 0xFFU;
            uint32_t x1 = (x0 + 1 < src_w) ? (x0 + 1) : x0;

            uint16_t p00 = src_pixels[(size_t)y0 * src_w + x0];
            uint16_t p10 = src_pixels[(size_t)y0 * src_w + x1];
            uint16_t p01 = src_pixels[(size_t)y1 * src_w + x0];
            uint16_t p11 = src_pixels[(size_t)y1 * src_w + x1];

            uint32_t w00 = (256U - fx) * (256U - fy);
            uint32_t w10 = fx * (256U - fy);
            uint32_t w01 = (256U - fx) * fy;
            uint32_t w11 = fx * fy;

            uint32_t r = (((p00 >> 11) & 0x1FU) * w00 + ((p10 >> 11) & 0x1FU) * w10 +
                          ((p01 >> 11) & 0x1FU) * w01 + ((p11 >> 11) & 0x1FU) * w11 + 32768U) >> 16;
            uint32_t g = (((p00 >> 5) & 0x3FU) * w00 + ((p10 >> 5) & 0x3FU) * w10 +
                          ((p01 >> 5) & 0x3FU) * w01 + ((p11 >> 5) & 0x3FU) * w11 + 32768U) >> 16;
            uint32_t b = ((p00 & 0x1FU) * w00 + (p10 & 0x1FU) * w10 +
                          (p01 & 0x1FU) * w01 + (p11 & 0x1FU) * w11 + 32768U) >> 16;
            dst_pixels[(size_t)y * dst_w + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

static void scale_rgb565(const uint8_t *src, uint16_t src_w, uint16_t src_h,
                         uint8_t *dst, uint16_t dst_w, uint16_t dst_h)
{
    const uint16_t *src_pixels = (const uint16_t *)src;
    uint16_t *dst_pixels = (uint16_t *)dst;

    if (src_w == dst_w && src_h == dst_h) {
        memcpy(dst_pixels, src_pixels, (size_t)dst_w * dst_h * sizeof(uint16_t));
        return;
    }
    /* Box-average when downscaling to avoid aliasing; bilinear-interpolate when upscaling small icons. */
    if (src_w >= dst_w && src_h >= dst_h) {
        scale_rgb565_box(src_pixels, src_w, src_h, dst_pixels, dst_w, dst_h);
    } else {
        scale_rgb565_bilinear(src_pixels, src_w, src_h, dst_pixels, dst_w, dst_h);
    }
}

esp_err_t system_ui_launcher_decode_jpeg_icon(const uint8_t *jpeg_data, size_t jpeg_data_size,
                                              uint16_t target_side, uint16_t corner_radius,
                                              uint8_t **out_pixels, size_t *out_pixels_size)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_io_t io = {0};
    jpeg_dec_header_info_t header = {0};
    uint8_t *decoded = NULL;
    uint8_t *scaled = NULL;
    int decoded_len = 0;
    size_t output_size = 0;
    jpeg_error_t jpeg_err;

    ESP_RETURN_ON_FALSE(jpeg_data && jpeg_data_size > 0 && jpeg_data_size <= INT_MAX && target_side > 0 && out_pixels && out_pixels_size,
                        ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid jpeg icon args");
    *out_pixels = NULL;
    *out_pixels_size = 0;

    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_err = jpeg_dec_open(&config, &decoder);
    ESP_RETURN_ON_FALSE(jpeg_err == JPEG_ERR_OK, ESP_FAIL, SYSTEM_UI_TAG, "jpeg icon decoder open failed: %d", jpeg_err);

    io.inbuf = (uint8_t *)jpeg_data;
    io.inbuf_len = (int)jpeg_data_size;
    jpeg_err = jpeg_dec_parse_header(decoder, &io, &header);
    if (jpeg_err != JPEG_ERR_OK || header.width == 0 || header.height == 0) {
        ESP_LOGW(SYSTEM_UI_TAG, "jpeg icon header invalid: err=%d size=%ux%u", jpeg_err, (unsigned)header.width, (unsigned)header.height);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_ARG;
    }
    /* Enforce the 128x128 icon dimension cap so temporary RGB565 decode memory stays bounded. */
    if (header.width > SYSTEM_UI_LAUNCHER_MAX_ICON_DIM || header.height > SYSTEM_UI_LAUNCHER_MAX_ICON_DIM) {
        ESP_LOGW(SYSTEM_UI_TAG, "jpeg icon exceeds %ux%u: %ux%u",
                 (unsigned)SYSTEM_UI_LAUNCHER_MAX_ICON_DIM, (unsigned)SYSTEM_UI_LAUNCHER_MAX_ICON_DIM,
                 (unsigned)header.width, (unsigned)header.height);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_SIZE;
    }

    decoded_len = (int)header.width * (int)header.height * (int)sizeof(uint16_t);
    decoded = (uint8_t *)jpeg_calloc_align((size_t)decoded_len, 16);
    if (!decoded) {
        ESP_LOGE(SYSTEM_UI_TAG, "alloc decoded jpeg icon failed: %d bytes", decoded_len);
        jpeg_dec_close(decoder);
        return ESP_ERR_NO_MEM;
    }

    io.outbuf = decoded;
    jpeg_err = jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "jpeg icon decode failed: %d", jpeg_err);
        jpeg_free_align(decoded);
        return ESP_FAIL;
    }

    /* Allocate RGB565 pixels followed by the A8 plane so rounded corners and border are baked once at load time. */
    output_size = (size_t)target_side * (size_t)target_side * (sizeof(uint16_t) + sizeof(uint8_t));
    scaled = calloc(1, output_size);
    if (!scaled) {
        ESP_LOGE(SYSTEM_UI_TAG, "alloc scaled launcher icon failed");
        jpeg_free_align(decoded);
        return ESP_ERR_NO_MEM;
    }
    scale_rgb565(decoded, header.width, header.height, scaled, target_side, target_side);
    jpeg_free_align(decoded);
    decoded = NULL;

    system_ui_launcher_bake_rounded_icon_rgb565a8((const uint16_t *)scaled, target_side, corner_radius, scaled);
    *out_pixels = scaled;
    *out_pixels_size = output_size;
    return ESP_OK;
}

#else

esp_err_t system_ui_launcher_decode_jpeg_icon(const uint8_t *jpeg_data, size_t jpeg_data_size,
                                              uint16_t target_side, uint16_t corner_radius,
                                              uint8_t **out_pixels, size_t *out_pixels_size)
{
    (void)jpeg_data;
    (void)jpeg_data_size;
    (void)target_side;
    (void)corner_radius;
    if (out_pixels) {
        *out_pixels = NULL;
    }
    if (out_pixels_size) {
        *out_pixels_size = 0;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
