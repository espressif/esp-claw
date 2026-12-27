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
#include "lua_image_ppa.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#define IMAGE_SLICE_MS 100
static const char slice_key;
#endif

#define LUA_IMAGE_MIN_JPEG_BUFFER_SIZE (64 * 1024)

static const char *TAG = "image_convert";

void lua_image_processing_init(lua_State *L)
{
#ifdef ESP_PLATFORM
    lua_pushinteger(L, xTaskGetTickCount());
    lua_rawsetp(L, LUA_REGISTRYINDEX, &slice_key);
#else
    (void)L;
#endif
}

bool lua_image_processing_stopped(lua_State *L)
{
#ifdef ESP_PLATFORM
    lua_rawgetp(L, LUA_REGISTRYINDEX, &slice_key);
    TickType_t last = (TickType_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (xTaskGetTickCount() - last >= pdMS_TO_TICKS(IMAGE_SLICE_MS)) {
        /* A plain taskYIELD cannot schedule the lower-priority idle task. */
        vTaskDelay(1);
        lua_image_processing_init(L);
    }
#endif
    return claw_lua_runtime_stop_requested(L);
}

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
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

static uint8_t lua_image_rgb888_to_gray(uint8_t r, uint8_t g, uint8_t b)
{
    /* Approximate BT.601 luma without per-pixel division. */
    return (uint8_t)((r * 77 + g * 150 + b * 29) >> 8);
}

void lua_image_unpack_pixel(const uint8_t *p, lua_image_format_t format, uint8_t rgba[4])
{
    if (p == NULL || rgba == NULL) {
        return;
    }
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
    case LUA_IMAGE_FORMAT_RGB565BE: {
        bool le = format == LUA_IMAGE_FORMAT_RGB565LE;
        uint16_t pixel = (uint16_t)p[le ? 0 : 1] | ((uint16_t)p[le ? 1 : 0] << 8);
        /* Replicate the most significant bits to cover the full 0..255 range. */
        rgba[0] = (uint8_t)(((pixel >> 8) & 0xf8) | (pixel >> 13));
        rgba[1] = (uint8_t)(((pixel >> 3) & 0xfc) | ((pixel >> 9) & 0x03));
        rgba[2] = (uint8_t)(((pixel << 3) & 0xf8) | ((pixel >> 2) & 0x07));
        break;
    }
    case LUA_IMAGE_FORMAT_RGB888:
        memmove(rgba, p, 3);
        break;
    case LUA_IMAGE_FORMAT_BGR888: {
        uint8_t blue = p[0];
        rgba[0] = p[2];
        rgba[1] = p[1];
        rgba[2] = blue;
        break;
    }
    case LUA_IMAGE_FORMAT_GRAY8:
        rgba[0] = rgba[1] = rgba[2] = p[0];
        break;
    case LUA_IMAGE_FORMAT_RGBA8888:
        memmove(rgba, p, 4);
        return;
    default:
        return;
    }
    rgba[3] = UINT8_MAX;
}

static uint8_t lua_image_blend(uint8_t color, uint8_t background, uint8_t alpha)
{
    return (uint8_t)((color * alpha + background * (255 - alpha) + 127) / 255);
}

static uint16_t lua_image_dither_rgb565(uint8_t r, uint8_t g, uint8_t b, int x, int y)
{
    static const uint8_t bayer[4][4] = {
        { 0,  8,  2, 10},
        {12,  4, 14,  6},
        { 3, 11,  1,  9},
        {15,  7, 13,  5},
    };
    /* Use the midpoint of each of the 16 threshold bins; black and white stay exact. */
    unsigned bias = (31U - 2U * bayer[y & 3][x & 3]) * 255U;
    unsigned red = (r * 31U * 32U + bias) / (255U * 32U);
    unsigned green = (g * 63U * 32U + bias) / (255U * 32U);
    unsigned blue = (b * 31U * 32U + bias) / (255U * 32U);
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

void lua_image_pack_pixel(uint8_t *p, lua_image_format_t format, const uint8_t rgba[4], int x, int y, const lua_image_color_opts_t *opts)
{
    if (p == NULL || rgba == NULL) {
        return;
    }
    if (format == LUA_IMAGE_FORMAT_RGBA8888) {
        memmove(p, rgba, 4);
        return;
    }
    uint8_t r = rgba[0], g = rgba[1], b = rgba[2], a = rgba[3];
    if (a != UINT8_MAX) {
        if (opts == NULL || !opts->has_background) {
            return;
        }
        r = lua_image_blend(r, (uint8_t)(opts->background >> 16), a);
        g = lua_image_blend(g, (uint8_t)(opts->background >> 8), a);
        b = lua_image_blend(b, (uint8_t)opts->background, a);
    }
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
    case LUA_IMAGE_FORMAT_RGB565BE: {
        bool le = format == LUA_IMAGE_FORMAT_RGB565LE;
        uint16_t pixel = opts && opts->dither ? lua_image_dither_rgb565(r, g, b, x, y) :
                         (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
        p[le ? 0 : 1] = (uint8_t)pixel;
        p[le ? 1 : 0] = (uint8_t)(pixel >> 8);
        break;
    }
    case LUA_IMAGE_FORMAT_RGB888:
    case LUA_IMAGE_FORMAT_BGR888:
        p[0] = format == LUA_IMAGE_FORMAT_RGB888 ? r : b;
        p[1] = g;
        p[2] = format == LUA_IMAGE_FORMAT_RGB888 ? b : r;
        break;
    case LUA_IMAGE_FORMAT_GRAY8:
        p[0] = lua_image_rgb888_to_gray(r, g, b);
        break;
    default:
        break;
    }
}

static bool lua_image_valid_dimensions(int width, int height)
{
    return width > 0 && height > 0 && (size_t)width <= LUA_IMAGE_MAX_PIXELS / (size_t)height;
}

static void lua_image_init_view(const lua_image_source_t *src, lua_image_view_t *out, lua_image_format_t format, const uint8_t *data, size_t bytes)
{
    out->data = data;
    out->bytes = bytes;
    out->width = src->width;
    out->height = src->height;
    out->format = format;
    out->owned = data != src->data;
    strlcpy(out->source_format, src->source_format, sizeof(out->source_format));
}

void lua_image_yuv_to_rgb(uint8_t y, uint8_t u, uint8_t v, uint8_t rgb[3])
{
    int c = y > 16 ? y - 16 : 0;
    int d = u - 128;
    int e = v - 128;
    rgb[0] = lua_image_clip_u8((298 * c + 409 * e + 128) >> 8);
    rgb[1] = lua_image_clip_u8((298 * c - 100 * d - 208 * e + 128) >> 8);
    rgb[2] = lua_image_clip_u8((298 * c + 516 * d + 128) >> 8);
}

static void lua_image_convert_yuv(const lua_image_source_t *src, size_t start, size_t end, uint8_t *pixels, lua_image_format_t format, size_t bpp)
{
    bool yuyv = src->format == LUA_IMAGE_FORMAT_YUYV;
    for (size_t i = start; i + 1 < end; i += 2) {
        const uint8_t *pair = src->data + i * 2;
        uint8_t u = pair[yuyv ? 1 : 0];
        uint8_t v = pair[yuyv ? 3 : 2];
        for (size_t j = 0; j < 2; ++j) {
            int y = pair[j * 2 + (yuyv ? 0 : 1)];
            if (format == LUA_IMAGE_FORMAT_GRAY8) {
                pixels[i + j] = (uint8_t)y;
                continue;
            }
            uint8_t rgba[4] = {0, 0, 0, UINT8_MAX};
            lua_image_yuv_to_rgb(y, u, v, rgba);
            lua_image_pack_pixel(pixels + (i + j) * bpp, format, rgba, 0, 0, NULL);
        }
    }
    /* An incomplete pair lacks a chroma sample. Repeat the last complete pixel. */
    if ((end & 1U) != 0) {
        if (end > 1) {
            memcpy(pixels + (end - 1) * bpp, pixels + (end - 2) * bpp, bpp);
        } else {
            const uint8_t black[4] = {0, 0, 0, UINT8_MAX};
            lua_image_pack_pixel(pixels, format, black, 0, 0, NULL);
        }
    }
}

static esp_err_t lua_image_convert_pixels(lua_State *L, const lua_image_source_t *src, size_t count, lua_image_format_t format, lua_image_view_t *out)
{
    size_t in_bpp = lua_image_format_bytes_per_pixel(src->format);
    size_t out_bpp = lua_image_format_bytes_per_pixel(format);
    if (!in_bpp || !out_bpp) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (src->bytes / in_bpp < count || count > SIZE_MAX / out_bpp) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (src->format == format) {
        lua_image_init_view(src, out, format, src->data, src->bytes);
        return ESP_OK;
    }
    if ((format == LUA_IMAGE_FORMAT_RGB565LE || format == LUA_IMAGE_FORMAT_BGR888) &&
            lua_image_ppa_transform(L, src, format, src->width, src->height, out) == ESP_OK) {
        return ESP_OK;
    }
    uint8_t *pixels = lua_image_alloc_pixels(L, count * out_bpp);
    if (pixels == NULL) {
        ESP_LOGE(TAG, "pixel conversion alloc failed: %u bytes", (unsigned)(count * out_bpp));
        return ESP_ERR_NO_MEM;
    }
    _Static_assert(LUA_IMAGE_POLL_PIXELS % 2 == 0, "YUV pairs must stay in the same span");
    for (size_t start = 0; start < count; start += LUA_IMAGE_POLL_PIXELS) {
        if (lua_image_processing_stopped(L)) {
            free(pixels);
            pixels = NULL;
            return ESP_ERR_NOT_FINISHED;
        }
        size_t end = count - start < LUA_IMAGE_POLL_PIXELS ? count : start + LUA_IMAGE_POLL_PIXELS;
        if (src->format == LUA_IMAGE_FORMAT_YUYV || src->format == LUA_IMAGE_FORMAT_UYVY) {
            lua_image_convert_yuv(src, start, end, pixels, format, out_bpp);
            continue;
        }
        for (size_t i = start; i < end; ++i) {
            uint8_t rgba[4];
            lua_image_unpack_pixel(src->data + i * in_bpp, src->format, rgba);
            lua_image_pack_pixel(pixels + i * out_bpp, format, rgba, 0, 0, NULL);
        }
    }
    lua_image_init_view(src, out, format, pixels, count * out_bpp);
    return ESP_OK;
}

static esp_err_t repack_jpeg_rgb(lua_State *L, uint8_t *pixels, size_t count, lua_image_format_t format)
{
    for (size_t start = 0; start < count; start += LUA_IMAGE_POLL_PIXELS) {
        if (lua_image_processing_stopped(L)) {
            return ESP_ERR_NOT_FINISHED;
        }
        size_t end = count - start < LUA_IMAGE_POLL_PIXELS ? count : start + LUA_IMAGE_POLL_PIXELS;
        if (format == LUA_IMAGE_FORMAT_BGR888) {
            for (size_t i = start; i < end; ++i) {
                uint8_t *p = pixels + i * 3;
                uint8_t red = p[0];
                p[0] = p[2];
                p[2] = red;
            }
        } else if (format == LUA_IMAGE_FORMAT_RGBA8888) {
            /* Expand from the end so writes never overwrite unread RGB triples. */
            for (size_t i = count - start; i > count - end; --i) {
                lua_image_unpack_pixel(pixels + (i - 1) * 3, LUA_IMAGE_FORMAT_RGB888, pixels + (i - 1) * 4);
            }
        } else {
            for (size_t i = start; i < end; ++i) {
                const uint8_t *p = pixels + i * 3;
                pixels[i] = lua_image_rgb888_to_gray(p[0], p[1], p[2]);
            }
        }
    }
    return ESP_OK;
}

static esp_err_t lua_image_decode_jpeg(lua_State *L, const lua_image_source_t *src, lua_image_format_t format, lua_image_view_t *out)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_header_info_t header = {0};
    size_t bpp = lua_image_format_bytes_per_pixel(format);
    if (src->bytes > INT_MAX || !bpp) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (format == LUA_IMAGE_FORMAT_RGB565LE) {
        config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    } else if (format == LUA_IMAGE_FORMAT_RGB565BE) {
        config.output_type = JPEG_PIXEL_FORMAT_RGB565_BE;
    } else {
        config.output_type = JPEG_PIXEL_FORMAT_RGB888;
    }
    jpeg_error_t jpeg_err = jpeg_dec_open(&config, &decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_open failed: %d", jpeg_err);
        return ESP_FAIL;
    }
    jpeg_dec_io_t io = {.inbuf = (uint8_t *)src->data, .inbuf_len = (int)src->bytes};
    jpeg_err = jpeg_dec_parse_header(decoder, &io, &header);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_parse_header failed: %d", jpeg_err);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t alloc_bpp = format == LUA_IMAGE_FORMAT_GRAY8 ? 3 : bpp;
    size_t count = (size_t)header.width * header.height;
    if (!lua_image_valid_dimensions(header.width, header.height) || count > INT_MAX / alloc_bpp) {
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *pixels = lua_image_alloc_pixels(L, count * alloc_bpp);
    if (pixels == NULL) {
        ESP_LOGE(TAG, "JPEG decode alloc failed: %u bytes", (unsigned)(count * alloc_bpp));
        jpeg_dec_close(decoder);
        return ESP_ERR_NO_MEM;
    }
    io.outbuf = pixels;
    jpeg_err = jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_process failed: %d", jpeg_err);
        free(pixels);
        pixels = NULL;
        return ESP_FAIL;
    }

    if (format == LUA_IMAGE_FORMAT_BGR888 || format == LUA_IMAGE_FORMAT_RGBA8888 || format == LUA_IMAGE_FORMAT_GRAY8) {
        esp_err_t err = repack_jpeg_rgb(L, pixels, count, format);
        if (err != ESP_OK) {
            free(pixels);
            pixels = NULL;
            return err;
        }
    }
    if (format == LUA_IMAGE_FORMAT_GRAY8) {
        /* Keep the decoded block if there is no headroom to shrink it. */
        uint8_t *compact = lua_image_alloc_pixels(L, count);
        if (compact != NULL) {
            memcpy(compact, pixels, count);
            free(pixels);
            pixels = compact;
        }
    }
    lua_image_init_view(src, out, format, pixels, count * bpp);
    out->width = header.width;
    out->height = header.height;
    return ESP_OK;
}

static esp_err_t lua_image_encode_to_jpeg(lua_State *L, const lua_image_source_t *src, size_t count, lua_image_view_t *out)
{
    jpeg_enc_config_t config = DEFAULT_JPEG_ENC_CONFIG();
    jpeg_enc_handle_t encoder = NULL;
    lua_image_view_t input = {0};
    size_t out_capacity = count < LUA_IMAGE_MIN_JPEG_BUFFER_SIZE ? LUA_IMAGE_MIN_JPEG_BUFFER_SIZE : count;
    int out_len = 0;

    config.width = src->width;
    config.height = src->height;
    config.subsampling = JPEG_SUBSAMPLE_422;
    config.quality = LUA_IMAGE_JPEG_QUALITY;
    lua_image_format_t input_format = src->format;
    switch (src->format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        config.src_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        break;
    case LUA_IMAGE_FORMAT_RGB565BE:
        config.src_type = JPEG_PIXEL_FORMAT_RGB565_BE;
        break;
    case LUA_IMAGE_FORMAT_YUYV:
        config.src_type = JPEG_PIXEL_FORMAT_YCbYCr;
        break;
    case LUA_IMAGE_FORMAT_UYVY:
        config.src_type = JPEG_PIXEL_FORMAT_CbYCrY;
        break;
    case LUA_IMAGE_FORMAT_RGB888:
    case LUA_IMAGE_FORMAT_BGR888:
    case LUA_IMAGE_FORMAT_GRAY8:
        input_format = LUA_IMAGE_FORMAT_RGB888;
        config.src_type = JPEG_PIXEL_FORMAT_RGB888;
        break;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = lua_image_convert_pixels(L, src, count, input_format, &input);
    if (err != ESP_OK) {
        return err;
    }
    size_t input_size = count * lua_image_format_bytes_per_pixel(input_format);
    if (input_size > INT_MAX || out_capacity > INT_MAX) {
        lua_image_release_view(&input);
        return ESP_ERR_INVALID_SIZE;
    }
    /* Only borrowed frames may lack the alignment required by the encoder. */
    if (!input.owned && (uintptr_t)input.data % LUA_IMAGE_FRAME_ALIGNMENT != 0) {
        uint8_t *aligned = lua_image_alloc_pixels(L, input_size);
        if (!aligned) {
            return ESP_ERR_NO_MEM;
        }
        memcpy(aligned, input.data, input_size);
        input.data = aligned;
        input.owned = true;
    }
    uint8_t *jpeg = lua_image_alloc_pixels(L, out_capacity);
    if (!jpeg) {
        ESP_LOGE(TAG, "JPEG output alloc failed: need=%u free=%u largest=%u", (unsigned)out_capacity,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
        lua_image_release_view(&input);
        return ESP_ERR_NO_MEM;
    }
    jpeg_error_t jpeg_err = jpeg_enc_open(&config, &encoder);
    if (jpeg_err == JPEG_ERR_OK) {
        jpeg_err = jpeg_enc_process(encoder, (uint8_t *)input.data, (int)input_size, jpeg, (int)out_capacity, &out_len);
        jpeg_enc_close(encoder);
    }
    lua_image_release_view(&input);
    if (jpeg_err != JPEG_ERR_OK || out_len <= 0 || (size_t)out_len > out_capacity) {
        ESP_LOGE(TAG, "JPEG encode failed: err=%d out_len=%d", jpeg_err, out_len);
        free(jpeg);
        jpeg = NULL;
        return ESP_FAIL;
    }

    if ((size_t)out_len < out_capacity / 2) {
        /* Shrink oversized buffers so cached JPEG frames do not waste PSRAM. */
        uint8_t *compact = lua_image_alloc_pixels(L, (size_t)out_len);
        if (compact != NULL) {
            memcpy(compact, jpeg, (size_t)out_len);
            free(jpeg);
            jpeg = compact;
        }
    }
    lua_image_init_view(src, out, LUA_IMAGE_FORMAT_JPEG, jpeg, (size_t)out_len);
    return ESP_OK;
}

esp_err_t lua_image_convert_view(lua_State *L, const lua_image_source_t *src, lua_image_format_t format, lua_image_view_t *out)
{
    if (src == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (src->data == NULL || src->bytes == 0 || !lua_image_valid_dimensions(src->width, src->height)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (src->format == LUA_IMAGE_FORMAT_RGBA8888 && format != LUA_IMAGE_FORMAT_RGBA8888) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t count = (size_t)src->width * src->height;
    bool encoded = src->format == LUA_IMAGE_FORMAT_JPEG || src->format == LUA_IMAGE_FORMAT_MJPEG;
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
    case LUA_IMAGE_FORMAT_RGB565BE:
    case LUA_IMAGE_FORMAT_RGB888:
    case LUA_IMAGE_FORMAT_BGR888:
    case LUA_IMAGE_FORMAT_GRAY8:
    case LUA_IMAGE_FORMAT_RGBA8888:
        if (encoded) {
            return lua_image_decode_jpeg(L, src, format, out);
        }
        return lua_image_convert_pixels(L, src, count, format, out);
    case LUA_IMAGE_FORMAT_JPEG:
    case LUA_IMAGE_FORMAT_MJPEG:
        if (encoded) {
            lua_image_init_view(src, out, format, src->data, src->bytes);
            return ESP_OK;
        }
        if (format == LUA_IMAGE_FORMAT_JPEG) {
            return lua_image_encode_to_jpeg(L, src, count, out);
        }
        return ESP_ERR_NOT_SUPPORTED;
    case LUA_IMAGE_FORMAT_YUYV:
    case LUA_IMAGE_FORMAT_UYVY:
        if (src->format == format) {
            return lua_image_convert_pixels(L, src, count, format, out);
        }
        return ESP_ERR_NOT_SUPPORTED;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
}
