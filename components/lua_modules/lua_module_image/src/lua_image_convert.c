/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_convert.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_jpeg_enc.h"
#include "esp_log.h"
#include "esp_check.h"
#include "lua_image_ppa.h"

#define LUA_IMAGE_MIN_JPEG_BUFFER_SIZE (64 * 1024)

static const char *TAG = "image_convert";

uint8_t *lua_image_alloc_pixels(lua_State *L, size_t bytes)
{
    return claw_lua_alloc_native(L, bytes, LUA_IMAGE_FRAME_ALIGNMENT, LUA_IMAGE_FRAME_CAPS);
}

void lua_image_release_view(lua_image_view_t *view)
{
    if (!view) {
        return;
    }
    if (view->owned) {
        free((void *)view->data);
    }
    memset(view, 0, sizeof(*view));
}

static uint8_t lua_image_clip_u8(int value)
{
    if (value < 0) {
        return 0;
    }
    if (value > 255) {
        return 255;
    }
    return (uint8_t)value;
}

static uint16_t lua_image_rgb888_to_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | ((b & 0xF8) >> 3));
}

static uint8_t lua_image_rgb888_to_gray(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint8_t)(((uint16_t)r * 77 + (uint16_t)g * 150 + (uint16_t)b * 29) >> 8);
}

static uint8_t lua_image_rgb565_to_gray(uint16_t pixel)
{
    uint16_t r = (uint16_t)(((pixel >> 8) & 0xf8) | ((pixel >> 13) & 0x07));
    uint16_t g = (uint16_t)(((pixel >> 3) & 0xfc) | ((pixel >> 9) & 0x03));
    uint16_t b = (uint16_t)(((pixel << 3) & 0xf8) | ((pixel >> 2) & 0x07));

    /* Approximate BT.601 luma with shift-based RGB565 expansion and no per-pixel division. */
    return (uint8_t)((r * 77 + g * 150 + b * 29) >> 8);
}

static void lua_image_rgb565_to_rgb888(uint16_t pixel, uint8_t *r, uint8_t *g, uint8_t *b)
{
    *r = (uint8_t)(((pixel >> 8) & 0xf8) | ((pixel >> 13) & 0x07));
    *g = (uint8_t)(((pixel >> 3) & 0xfc) | ((pixel >> 9) & 0x03));
    *b = (uint8_t)(((pixel << 3) & 0xf8) | ((pixel >> 2) & 0x07));
}

static uint16_t lua_image_yuv_to_rgb565(int y, int u, int v)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;
    uint8_t r;
    uint8_t g;
    uint8_t b;

    if (c < 0) {
        c = 0;
    }
    r = lua_image_clip_u8((298 * c + 409 * e + 128) >> 8);
    g = lua_image_clip_u8((298 * c - 100 * d - 208 * e + 128) >> 8);
    b = lua_image_clip_u8((298 * c + 516 * d + 128) >> 8);
    return lua_image_rgb888_to_rgb565(r, g, b);
}

static void lua_image_yuv_to_rgb888(int y, int u, int v, uint8_t *r, uint8_t *g, uint8_t *b)
{
    int c = y - 16;
    int d = u - 128;
    int e = v - 128;

    if (c < 0) {
        c = 0;
    }
    *r = lua_image_clip_u8((298 * c + 409 * e + 128) >> 8);
    *g = lua_image_clip_u8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = lua_image_clip_u8((298 * c + 516 * d + 128) >> 8);
}

static esp_err_t lua_image_checked_pixel_count(int width, int height, size_t *out_pixels)
{
    size_t pixels;

    if (out_pixels == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_pixels = 0;
    if (width <= 0 || height <= 0 || (size_t)width > SIZE_MAX / (size_t)height) {
        ESP_LOGE(TAG, "invalid image dimensions: %dx%d", width, height);
        return ESP_ERR_INVALID_SIZE;
    }

    pixels = (size_t)width * (size_t)height;
    if (pixels == 0 || pixels > LUA_IMAGE_MAX_PIXELS) {
        ESP_LOGE(TAG, "image exceeds pixel limit: %u pixels (limit=%u)", (unsigned)pixels, (unsigned)LUA_IMAGE_MAX_PIXELS);
        return ESP_ERR_INVALID_SIZE;
    }

    *out_pixels = pixels;
    return ESP_OK;
}

static esp_err_t lua_image_checked_data_bytes(size_t pixels, size_t bytes_per_pixel, size_t *out_bytes)
{
    if (out_bytes == NULL || bytes_per_pixel == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pixels > SIZE_MAX / bytes_per_pixel) {
        ESP_LOGE(TAG, "image byte size overflow: pixels=%u bpp=%u", (unsigned)pixels, (unsigned)bytes_per_pixel);
        return ESP_ERR_INVALID_SIZE;
    }
    *out_bytes = pixels * bytes_per_pixel;
    return ESP_OK;
}

static void lua_image_init_owned_view(const lua_image_source_t *src, lua_image_view_t *out, uint8_t *data, size_t bytes, lua_image_format_t format)
{
    out->data = data;
    out->bytes = bytes;
    out->width = src->width;
    out->height = src->height;
    out->format = format;
    out->owned = true;
    strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
}

static void lua_image_init_borrowed_view(const lua_image_source_t *src, lua_image_view_t *out, lua_image_format_t format)
{
    out->data = src->data;
    out->bytes = src->bytes;
    out->width = src->width;
    out->height = src->height;
    out->format = format;
    out->owned = false;
    strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
}

static esp_err_t lua_image_decode_jpeg_to_rgb565le(lua_State *L, const lua_image_source_t *src, lua_image_view_t *out)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_io_t io = {0};
    jpeg_dec_header_info_t header = {0};
    uint8_t *pixels = NULL;
    size_t pixel_count = 0;
    int out_len = 0;
    jpeg_error_t jpeg_err;
    esp_err_t err;

    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_err = jpeg_dec_open(&config, &decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_open failed: %d", jpeg_err);
        return ESP_FAIL;
    }
    if (src->bytes > INT_MAX) {
        ESP_LOGE(TAG, "JPEG input too large: %u bytes", (unsigned)src->bytes);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_SIZE;
    }

    io.inbuf = (uint8_t *)src->data;
    io.inbuf_len = (int)src->bytes;
    jpeg_err = jpeg_dec_parse_header(decoder, &io, &header);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_parse_header failed: %d", jpeg_err);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_RESPONSE;
    }

    err = lua_image_checked_pixel_count((int)header.width, (int)header.height, &pixel_count);
    if (err != ESP_OK || header.height == 0 || header.width > (uint32_t)INT_MAX / 2 / header.height) {
        ESP_LOGE(TAG, "JPEG header invalid size: %ux%u", (unsigned)header.width, (unsigned)header.height);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_SIZE;
    }

    out_len = (int)header.width * (int)header.height * 2;
    pixels = lua_image_alloc_pixels(L, (size_t)out_len);
    if (!pixels) {
        ESP_LOGE(TAG, "JPEG decode RGB565 buffer alloc failed: %u bytes", (unsigned)out_len);
        jpeg_dec_close(decoder);
        return ESP_ERR_NO_MEM;
    }
    memset(pixels, 0, (size_t)out_len);

    io.outbuf = pixels;
    jpeg_err = jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_process failed: %d", jpeg_err);
        free(pixels);
        return ESP_FAIL;
    }

    out->data = pixels;
    out->bytes = (size_t)out_len;
    out->width = (int)header.width;
    out->height = (int)header.height;
    out->format = LUA_IMAGE_FORMAT_RGB565LE;
    out->owned = true;
    strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
    return ESP_OK;
}

static esp_err_t lua_image_require_rgb565le(lua_State *L, const lua_image_source_t *src, lua_image_view_t *out)
{
    size_t pixel_count = 0;
    size_t required_bytes = 0;
    uint16_t *pixels = NULL;
    esp_err_t err = lua_image_checked_pixel_count(src->width, src->height, &pixel_count);

    if (err != ESP_OK) {
        return err;
    }

    if (src->format == LUA_IMAGE_FORMAT_JPEG || src->format == LUA_IMAGE_FORMAT_MJPEG) {
        return lua_image_decode_jpeg_to_rgb565le(L, src, out);
    }
    if (src->format == LUA_IMAGE_FORMAT_RGB565LE) {
        ESP_RETURN_ON_ERROR(lua_image_checked_data_bytes(pixel_count, 2, &required_bytes), TAG, "RGB565 size check failed");
        lua_image_init_borrowed_view(src, out, LUA_IMAGE_FORMAT_RGB565LE);
        return src->bytes >= required_bytes ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }

    ESP_RETURN_ON_ERROR(lua_image_checked_data_bytes(pixel_count, sizeof(uint16_t), &required_bytes), TAG, "RGB565 alloc size check failed");
    if (lua_image_ppa_transform(L, src, LUA_IMAGE_FORMAT_RGB565LE, src->width, src->height, out) == ESP_OK) {
        return ESP_OK;
    }
    pixels = (uint16_t *)lua_image_alloc_pixels(L, required_bytes);
    if (!pixels) {
        ESP_LOGE(TAG, "display conversion buffer alloc failed: %u bytes", (unsigned)required_bytes);
        return ESP_ERR_NO_MEM;
    }

    switch (src->format) {
    case LUA_IMAGE_FORMAT_RGB565BE:
        if (src->bytes < required_bytes) {
            free(pixels);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            pixels[i] = ((uint16_t)src->data[i * 2] << 8) | src->data[i * 2 + 1];
        }
        break;
    case LUA_IMAGE_FORMAT_RGB888:
    case LUA_IMAGE_FORMAT_BGR888:
        err = lua_image_checked_data_bytes(pixel_count, 3, &required_bytes);
        if (err != ESP_OK) {
            free(pixels);
            return err;
        }
        if (src->bytes < required_bytes) {
            free(pixels);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            const uint8_t *p = src->data + i * 3;
            pixels[i] = src->format == LUA_IMAGE_FORMAT_RGB888 ?
                        lua_image_rgb888_to_rgb565(p[0], p[1], p[2]) :
                        lua_image_rgb888_to_rgb565(p[2], p[1], p[0]);
        }
        break;
    case LUA_IMAGE_FORMAT_GRAY8:
        if (src->bytes < pixel_count) {
            free(pixels);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            pixels[i] = lua_image_rgb888_to_rgb565(src->data[i], src->data[i], src->data[i]);
        }
        break;
    case LUA_IMAGE_FORMAT_YUYV:
    case LUA_IMAGE_FORMAT_UYVY:
        err = lua_image_checked_data_bytes(pixel_count, 2, &required_bytes);
        if (err != ESP_OK) {
            free(pixels);
            return err;
        }
        if (src->bytes < required_bytes) {
            free(pixels);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i + 1 < pixel_count; i += 2) {
            const uint8_t *p = src->data + i * 2;
            int y0 = src->format == LUA_IMAGE_FORMAT_YUYV ? p[0] : p[1];
            int u = src->format == LUA_IMAGE_FORMAT_YUYV ? p[1] : p[0];
            int y1 = src->format == LUA_IMAGE_FORMAT_YUYV ? p[2] : p[3];
            int v = src->format == LUA_IMAGE_FORMAT_YUYV ? p[3] : p[2];
            pixels[i] = lua_image_yuv_to_rgb565(y0, u, v);
            pixels[i + 1] = lua_image_yuv_to_rgb565(y1, u, v);
        }
        if ((pixel_count & 1) != 0) {
            pixels[pixel_count - 1] = pixel_count > 1 ? pixels[pixel_count - 2] : lua_image_rgb888_to_rgb565(0, 0, 0);
        }
        break;
    default:
        free(pixels);
        return ESP_ERR_NOT_SUPPORTED;
    }

    err = lua_image_checked_data_bytes(pixel_count, 2, &required_bytes);
    if (err != ESP_OK) {
        free(pixels);
        return err;
    }
    lua_image_init_owned_view(src, out, (uint8_t *)pixels, required_bytes, LUA_IMAGE_FORMAT_RGB565LE);
    return ESP_OK;
}

static esp_err_t lua_image_require_bgr888(lua_State *L, const lua_image_source_t *src, lua_image_view_t *out)
{
    size_t pixel_count = 0;
    size_t required_bytes = 0;
    uint8_t *pixels = NULL;
    esp_err_t err = lua_image_checked_pixel_count(src->width, src->height, &pixel_count);

    if (err != ESP_OK) {
        return err;
    }
    ESP_RETURN_ON_ERROR(lua_image_checked_data_bytes(pixel_count, 3, &required_bytes), TAG, "BGR888 size check failed");

    if (src->format == LUA_IMAGE_FORMAT_BGR888) {
        lua_image_init_borrowed_view(src, out, LUA_IMAGE_FORMAT_BGR888);
        return src->bytes >= required_bytes ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    if (src->format == LUA_IMAGE_FORMAT_JPEG || src->format == LUA_IMAGE_FORMAT_MJPEG) {
        lua_image_view_t rgb565 = {0};
        lua_image_source_t rgb565_src = {0};
        err = lua_image_require_rgb565le(L, src, &rgb565);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "JPEG BGR888 decode through RGB565 failed: %s", esp_err_to_name(err));
            return err;
        }
        rgb565_src.data = rgb565.data;
        rgb565_src.bytes = rgb565.bytes;
        rgb565_src.width = rgb565.width;
        rgb565_src.height = rgb565.height;
        rgb565_src.format = LUA_IMAGE_FORMAT_RGB565LE;
        strlcpy(rgb565_src.source_format, src->source_format, sizeof(rgb565_src.source_format));
        err = lua_image_require_bgr888(L, &rgb565_src, out);
        lua_image_release_view(&rgb565);
        return err;
    }

    if (lua_image_ppa_transform(L, src, LUA_IMAGE_FORMAT_BGR888, src->width, src->height, out) == ESP_OK) {
        return ESP_OK;
    }
    pixels = lua_image_alloc_pixels(L, required_bytes);
    if (!pixels) {
        ESP_LOGE(TAG, "BGR888 conversion buffer alloc failed: %u bytes", (unsigned)required_bytes);
        return ESP_ERR_NO_MEM;
    }

    switch (src->format) {
    case LUA_IMAGE_FORMAT_RGB888:
        if (src->bytes < required_bytes) {
            free(pixels);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            const uint8_t *s = src->data + i * 3;
            uint8_t *d = pixels + i * 3;
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
        }
        break;
    case LUA_IMAGE_FORMAT_RGB565LE:
    case LUA_IMAGE_FORMAT_RGB565BE: {
        size_t src_bytes = 0;
        err = lua_image_checked_data_bytes(pixel_count, 2, &src_bytes);
        if (err != ESP_OK) {
            goto fail;
        }
        if (src->bytes < src_bytes) {
            err = ESP_ERR_INVALID_SIZE;
            goto fail;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            uint16_t pixel = src->format == LUA_IMAGE_FORMAT_RGB565LE ?
                             ((uint16_t)src->data[i * 2] | ((uint16_t)src->data[i * 2 + 1] << 8)) :
                             (((uint16_t)src->data[i * 2] << 8) | src->data[i * 2 + 1]);
            uint8_t r = 0;
            uint8_t g = 0;
            uint8_t b = 0;
            uint8_t *d = pixels + i * 3;
            lua_image_rgb565_to_rgb888(pixel, &r, &g, &b);
            d[0] = b;
            d[1] = g;
            d[2] = r;
        }
        break;
    }
    case LUA_IMAGE_FORMAT_GRAY8:
        if (src->bytes < pixel_count) {
            err = ESP_ERR_INVALID_SIZE;
            goto fail;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            pixels[i * 3] = src->data[i];
            pixels[i * 3 + 1] = src->data[i];
            pixels[i * 3 + 2] = src->data[i];
        }
        break;
    case LUA_IMAGE_FORMAT_YUYV:
    case LUA_IMAGE_FORMAT_UYVY: {
        size_t src_bytes = 0;
        err = lua_image_checked_data_bytes(pixel_count, 2, &src_bytes);
        if (err != ESP_OK) {
            goto fail;
        }
        if (src->bytes < src_bytes) {
            err = ESP_ERR_INVALID_SIZE;
            goto fail;
        }
        for (size_t i = 0; i + 1 < pixel_count; i += 2) {
            const uint8_t *p = src->data + i * 2;
            uint8_t r = 0;
            uint8_t g = 0;
            uint8_t b = 0;
            int y0 = src->format == LUA_IMAGE_FORMAT_YUYV ? p[0] : p[1];
            int u = src->format == LUA_IMAGE_FORMAT_YUYV ? p[1] : p[0];
            int y1 = src->format == LUA_IMAGE_FORMAT_YUYV ? p[2] : p[3];
            int v = src->format == LUA_IMAGE_FORMAT_YUYV ? p[3] : p[2];
            lua_image_yuv_to_rgb888(y0, u, v, &r, &g, &b);
            pixels[i * 3] = b;
            pixels[i * 3 + 1] = g;
            pixels[i * 3 + 2] = r;
            lua_image_yuv_to_rgb888(y1, u, v, &r, &g, &b);
            pixels[(i + 1) * 3] = b;
            pixels[(i + 1) * 3 + 1] = g;
            pixels[(i + 1) * 3 + 2] = r;
        }
        if ((pixel_count & 1U) != 0) {
            size_t last = pixel_count - 1;
            pixels[last * 3] = pixel_count > 1 ? pixels[(last - 1) * 3] : 0;
            pixels[last * 3 + 1] = pixel_count > 1 ? pixels[(last - 1) * 3 + 1] : 0;
            pixels[last * 3 + 2] = pixel_count > 1 ? pixels[(last - 1) * 3 + 2] : 0;
        }
        break;
    }
    default:
        ESP_LOGE(TAG, "frame format %s cannot be provided as BGR888", lua_image_format_name(src->format));
        err = ESP_ERR_NOT_SUPPORTED;
        goto fail;
    }

    lua_image_init_owned_view(src, out, pixels, required_bytes, LUA_IMAGE_FORMAT_BGR888);
    return ESP_OK;

fail:
    free(pixels);
    return err;
}

static esp_err_t lua_image_require_gray8(lua_State *L, const lua_image_source_t *src, lua_image_view_t *out)
{
    size_t pixel_count = 0;
    size_t required_bytes = 0;
    uint8_t *gray = NULL;
    esp_err_t err = lua_image_checked_pixel_count(src->width, src->height, &pixel_count);

    if (err != ESP_OK) {
        return err;
    }

    if (src->format == LUA_IMAGE_FORMAT_GRAY8) {
        lua_image_init_borrowed_view(src, out, LUA_IMAGE_FORMAT_GRAY8);
        return src->bytes >= pixel_count ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    if (src->format == LUA_IMAGE_FORMAT_JPEG || src->format == LUA_IMAGE_FORMAT_MJPEG) {
        lua_image_view_t rgb = {0};
        err = lua_image_require_rgb565le(L, src, &rgb);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "JPEG gray decode through RGB565 failed: %s", esp_err_to_name(err));
            return err;
        }
        size_t rgb_pixels = 0;
        size_t rgb_bytes = 0;
        err = lua_image_checked_pixel_count(rgb.width, rgb.height, &rgb_pixels);
        if (err == ESP_OK) {
            err = lua_image_checked_data_bytes(rgb_pixels, 2, &rgb_bytes);
        }
        if (err != ESP_OK || rgb.bytes < rgb_bytes) {
            lua_image_release_view(&rgb);
            return err != ESP_OK ? err : ESP_ERR_INVALID_SIZE;
        }
        uint8_t *buf = (uint8_t *)rgb.data;
        for (size_t i = 0; i < rgb_pixels; i++) {
            uint16_t pixel = (uint16_t)buf[i * 2] | ((uint16_t)buf[i * 2 + 1] << 8);
            buf[i] = lua_image_rgb565_to_gray(pixel);
        }
        /* Shrink from 2 B/px to 1 B/px when headroom permits; keep the decoded block if tight. */
        uint8_t *compact = lua_image_alloc_pixels(L, rgb_pixels);
        if (compact != NULL) {
            memcpy(compact, buf, rgb_pixels);
            free(buf);
            buf = compact;
        }
        out->data = buf;
        out->bytes = rgb_pixels;
        out->width = rgb.width;
        out->height = rgb.height;
        out->format = LUA_IMAGE_FORMAT_GRAY8;
        out->owned = true;
        strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
        return ESP_OK;
    }

    gray = lua_image_alloc_pixels(L, pixel_count);
    if (!gray) {
        ESP_LOGE(TAG, "motion gray buffer alloc failed: %u bytes", (unsigned)pixel_count);
        return ESP_ERR_NO_MEM;
    }

    switch (src->format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
    case LUA_IMAGE_FORMAT_RGB565BE:
        err = lua_image_checked_data_bytes(pixel_count, 2, &required_bytes);
        if (err != ESP_OK) {
            free(gray);
            return err;
        }
        if (src->bytes < required_bytes) {
            free(gray);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            uint16_t pixel = src->format == LUA_IMAGE_FORMAT_RGB565LE ?
                             ((uint16_t)src->data[i * 2] | ((uint16_t)src->data[i * 2 + 1] << 8)) :
                             (((uint16_t)src->data[i * 2] << 8) | src->data[i * 2 + 1]);
            gray[i] = lua_image_rgb565_to_gray(pixel);
        }
        break;
    case LUA_IMAGE_FORMAT_RGB888:
    case LUA_IMAGE_FORMAT_BGR888:
        err = lua_image_checked_data_bytes(pixel_count, 3, &required_bytes);
        if (err != ESP_OK) {
            free(gray);
            return err;
        }
        if (src->bytes < required_bytes) {
            free(gray);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i < pixel_count; i++) {
            const uint8_t *p = src->data + i * 3;
            gray[i] = src->format == LUA_IMAGE_FORMAT_RGB888 ?
                      lua_image_rgb888_to_gray(p[0], p[1], p[2]) :
                      lua_image_rgb888_to_gray(p[2], p[1], p[0]);
        }
        break;
    case LUA_IMAGE_FORMAT_YUYV:
    case LUA_IMAGE_FORMAT_UYVY:
        err = lua_image_checked_data_bytes(pixel_count, 2, &required_bytes);
        if (err != ESP_OK) {
            free(gray);
            return err;
        }
        if (src->bytes < required_bytes) {
            free(gray);
            return ESP_ERR_INVALID_SIZE;
        }
        for (size_t i = 0; i + 1 < pixel_count; i += 2) {
            const uint8_t *p = src->data + i * 2;
            gray[i] = src->format == LUA_IMAGE_FORMAT_YUYV ? p[0] : p[1];
            gray[i + 1] = src->format == LUA_IMAGE_FORMAT_YUYV ? p[2] : p[3];
        }
        if ((pixel_count & 1) != 0) {
            gray[pixel_count - 1] = pixel_count > 1 ? gray[pixel_count - 2] : 0;
        }
        break;
    default:
        free(gray);
        return ESP_ERR_NOT_SUPPORTED;
    }

    lua_image_init_owned_view(src, out, gray, pixel_count, LUA_IMAGE_FORMAT_GRAY8);
    return ESP_OK;
}

static bool lua_image_jpeg_source_type(lua_image_format_t format, jpeg_pixel_format_t *out_type)
{
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        *out_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        return true;
    case LUA_IMAGE_FORMAT_RGB565BE:
        *out_type = JPEG_PIXEL_FORMAT_RGB565_BE;
        return true;
    case LUA_IMAGE_FORMAT_YUYV:
        *out_type = JPEG_PIXEL_FORMAT_YCbYCr;
        return true;
    case LUA_IMAGE_FORMAT_UYVY:
        *out_type = JPEG_PIXEL_FORMAT_CbYCrY;
        return true;
    default:
        return false;
    }
}

static esp_err_t lua_image_encode_to_jpeg(lua_State *L, const lua_image_view_t *source, jpeg_pixel_format_t source_type,
                                          lua_image_view_t *out)
{
    jpeg_enc_config_t config = DEFAULT_JPEG_ENC_CONFIG();
    jpeg_enc_handle_t encoder = NULL;
    uint8_t *aligned_input = NULL;
    const uint8_t *input = source->data;
    uint8_t *jpeg = NULL;
    size_t pixel_count = 0;
    size_t input_size = 0;
    size_t out_capacity = 0;
    int out_len = 0;
    jpeg_error_t jpeg_err;
    esp_err_t err = lua_image_checked_pixel_count(source->width, source->height, &pixel_count);

    if (err != ESP_OK) {
        return err;
    }
    ESP_RETURN_ON_ERROR(lua_image_checked_data_bytes(pixel_count, 2, &input_size), TAG, "JPEG encode input size check failed");
    out_capacity = input_size / 2;
    if (out_capacity < LUA_IMAGE_MIN_JPEG_BUFFER_SIZE) {
        out_capacity = LUA_IMAGE_MIN_JPEG_BUFFER_SIZE;
    }
    if (source->bytes < input_size || input_size > INT_MAX || out_capacity > INT_MAX) {
        ESP_LOGE(TAG, "JPEG encode invalid size: input=%u output_capacity=%u", (unsigned)input_size, (unsigned)out_capacity);
        return ESP_ERR_INVALID_SIZE;
    }

    if ((uintptr_t)source->data % LUA_IMAGE_FRAME_ALIGNMENT != 0) {
        aligned_input = lua_image_alloc_pixels(L, input_size);
        if (!aligned_input) {
            ESP_LOGE(TAG, "JPEG encode aligned input alloc failed: %u bytes", (unsigned)input_size);
            return ESP_ERR_NO_MEM;
        }
        memcpy(aligned_input, source->data, input_size);
        input = aligned_input;
    }

    jpeg = lua_image_alloc_pixels(L, out_capacity);
    if (!jpeg) {
        ESP_LOGE(TAG, "JPEG output alloc failed: need=%u free=%u largest=%u", (unsigned)out_capacity,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        free(aligned_input);
        return ESP_ERR_NO_MEM;
    }

    config.width = source->width;
    config.height = source->height;
    config.src_type = source_type;
    config.subsampling = JPEG_SUBSAMPLE_422;
    config.quality = LUA_IMAGE_JPEG_QUALITY;
    jpeg_err = jpeg_enc_open(&config, &encoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_enc_open failed: %d", jpeg_err);
        free(jpeg);
        free(aligned_input);
        return ESP_FAIL;
    }

    jpeg_err = jpeg_enc_process(encoder, (uint8_t *)input, (int)input_size, jpeg, (int)out_capacity, &out_len);
    jpeg_enc_close(encoder);
    free(aligned_input);
    aligned_input = NULL;
    if (jpeg_err != JPEG_ERR_OK || out_len <= 0) {
        ESP_LOGE(TAG, "jpeg_enc_process failed: err=%d out_len=%d", jpeg_err, out_len);
        free(jpeg);
        jpeg = NULL;
        return ESP_FAIL;
    }

    if ((size_t)out_len < out_capacity / 2) {
        /* Shrink oversized input_size/2 buffer so cached JPEG frames do not waste PSRAM. */
        uint8_t *compact = lua_image_alloc_pixels(L, (size_t)out_len);
        if (compact != NULL) {
            memcpy(compact, jpeg, (size_t)out_len);
            free(jpeg);
            jpeg = compact;
        }
    }

    out->data = jpeg;
    out->bytes = (size_t)out_len;
    out->width = source->width;
    out->height = source->height;
    out->format = LUA_IMAGE_FORMAT_JPEG;
    out->owned = true;
    strlcpy(out->source_format, source->source_format, sizeof(out->source_format));
    return ESP_OK;
}

static esp_err_t lua_image_require_jpeg(lua_State *L, const lua_image_source_t *src, lua_image_view_t *out)
{
    lua_image_view_t source = {0};
    jpeg_pixel_format_t source_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    esp_err_t err;

    if (src->format == LUA_IMAGE_FORMAT_JPEG || src->format == LUA_IMAGE_FORMAT_MJPEG) {
        lua_image_init_borrowed_view(src, out, LUA_IMAGE_FORMAT_JPEG);
        return ESP_OK;
    }

    if (lua_image_jpeg_source_type(src->format, &source_type)) {
        lua_image_init_borrowed_view(src, &source, src->format);
    } else {
        err = lua_image_require_rgb565le(L, src, &source);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "JPEG encode source RGB565 conversion failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    err = lua_image_encode_to_jpeg(L, &source, source_type, out);
    lua_image_release_view(&source);
    return err;
}

esp_err_t lua_image_convert_view(lua_State *L, const lua_image_source_t *src, lua_image_format_t format, lua_image_view_t *out)
{
    size_t pixel_count = 0;

    if (src == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (src->data == NULL || src->bytes == 0 || src->width <= 0 || src->height <= 0) {
        ESP_LOGE(TAG, "invalid source image: %dx%d bytes=%u", src->width, src->height, (unsigned)src->bytes);
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_RETURN_ON_ERROR(lua_image_checked_pixel_count(src->width, src->height, &pixel_count), TAG, "source image size check failed");

    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        return lua_image_require_rgb565le(L, src, out);
    case LUA_IMAGE_FORMAT_BGR888:
        return lua_image_require_bgr888(L, src, out);
    case LUA_IMAGE_FORMAT_GRAY8:
        return lua_image_require_gray8(L, src, out);
    case LUA_IMAGE_FORMAT_JPEG:
        return lua_image_require_jpeg(L, src, out);
    case LUA_IMAGE_FORMAT_MJPEG:
        if (src->format == LUA_IMAGE_FORMAT_JPEG || src->format == LUA_IMAGE_FORMAT_MJPEG) {
            lua_image_init_borrowed_view(src, out, LUA_IMAGE_FORMAT_MJPEG);
            return ESP_OK;
        }
        ESP_LOGE(TAG, "frame format %s cannot be provided as MJPEG", lua_image_format_name(src->format));
        return ESP_ERR_NOT_SUPPORTED;
    default:
        if (src->format == format) {
            lua_image_init_borrowed_view(src, out, format);
            return ESP_OK;
        }
        ESP_LOGE(TAG, "frame format %s cannot be provided as %s", lua_image_format_name(src->format), lua_image_format_name(format));
        return ESP_ERR_NOT_SUPPORTED;
    }
}
