/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_png.h"
#include "lua_image_convert.h"
#include "lua_image_png.h"
#include "lua_image_ppa.h"
#include "src/libs/lodepng/lodepng.h"

#define SIM_PNG_MAX_FILE_BYTES (8U * 1024U * 1024U)
#define SIM_PNG_MAX_DIMENSION  4096U
#define SIM_PNG_RGB_CHANNELS   3U

esp_err_t lua_image_ppa_transform(lua_State *L, const lua_image_source_t *src, lua_image_format_t dst_format,
                                  int dst_width, int dst_height, lua_image_view_t *out)
{
    (void)L;
    (void)src;
    (void)dst_format;
    (void)dst_width;
    (void)dst_height;
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t lua_image_ppa_srm(lua_State *L, const lua_image_source_t *src, const lua_image_ppa_srm_t *params,
                            lua_image_view_t *out)
{
    (void)L;
    (void)src;
    (void)params;
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

static bool png_dimensions_valid(int width, int height)
{
    return width > 0 && (uint32_t)width <= SIM_PNG_MAX_DIMENSION &&
           height > 0 && (uint32_t)height <= SIM_PNG_MAX_DIMENSION &&
           (size_t)width <= LUA_IMAGE_MAX_PIXELS / (size_t)height;
}

esp_err_t lua_image_png_read(lua_State *L, const char *path, lua_image_view_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (lua_image_view_t) {
        0
    };
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return ESP_FAIL;
    }
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return size == 0 ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
    }
    if ((unsigned long)size > SIM_PNG_MAX_FILE_BYTES) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *raw = malloc((size_t)size);
    if (raw == NULL) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    size_t read_bytes = fread(raw, 1, (size_t)size, file);
    fclose(file);
    if (read_bytes != (size_t)size) {
        free(raw);
        raw = NULL;
        return ESP_FAIL;
    }

    unsigned width = 0;
    unsigned height = 0;
    uint8_t *decoded = NULL;
    unsigned png_err = lodepng_decode24(&decoded, &width, &height, raw, (size_t)size);
    free(raw);
    raw = NULL;
    if (png_err != 0 || decoded == NULL) {
        free(decoded);
        decoded = NULL;
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!png_dimensions_valid((int)width, (int)height)) {
        free(decoded);
        decoded = NULL;
        return ESP_ERR_INVALID_SIZE;
    }

    size_t bytes = (size_t)width * (size_t)height * SIM_PNG_RGB_CHANNELS;
    uint8_t *pixels = lua_image_alloc_pixels(L, bytes);
    if (pixels == NULL) {
        free(decoded);
        decoded = NULL;
        return ESP_ERR_NO_MEM;
    }
    memcpy(pixels, decoded, bytes);
    free(decoded);
    decoded = NULL;

    *out = (lua_image_view_t) {
        .data = pixels,
        .bytes = bytes,
        .width = (int)width,
        .height = (int)height,
        .format = LUA_IMAGE_FORMAT_RGB888,
        .owned = true,
        .source_format = "RGB3",
    };
    return ESP_OK;
}

static bool png_write_cancelled(void *ctx)
{
    return claw_lua_runtime_stop_requested(ctx);
}

static esp_err_t png_encode(const char *path, const lua_image_view_t *view, claw_lua_buffer_handle_t row, lua_State *L,
                            size_t *bytes)
{
    claw_png_format_t format;
    size_t pixel_bytes = SIM_PNG_RGB_CHANNELS;
    switch (view->format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        format = CLAW_PNG_RGB565LE;
        pixel_bytes = 2;
        break;
    case LUA_IMAGE_FORMAT_RGB565BE:
        format = CLAW_PNG_RGB565BE;
        pixel_bytes = 2;
        break;
    case LUA_IMAGE_FORMAT_RGB888:
        format = CLAW_PNG_RGB888;
        break;
    case LUA_IMAGE_FORMAT_BGR888:
        format = CLAW_PNG_BGR888;
        break;
    case LUA_IMAGE_FORMAT_GRAY8:
        format = CLAW_PNG_GRAY8;
        pixel_bytes = 1;
        break;
    case LUA_IMAGE_FORMAT_YUYV:
        format = CLAW_PNG_YUYV;
        pixel_bytes = 2;
        break;
    case LUA_IMAGE_FORMAT_UYVY:
        format = CLAW_PNG_UYVY;
        pixel_bytes = 2;
        break;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (!png_dimensions_valid(view->width, view->height) ||
            (size_t)view->width * (size_t)view->height * pixel_bytes > view->bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    const claw_png_config_t config = {
        .path = path,
        .pixels = view->data,
        .width = (uint32_t)view->width,
        .height = (uint32_t)view->height,
        .stride = (size_t)view->width * pixel_bytes,
        .format = format,
        .row_buffer = claw_lua_buffer_data(row),
        .row_capacity = claw_lua_buffer_capacity(row),
        .max_bytes = SIM_PNG_MAX_FILE_BYTES,
        .cancelled = png_write_cancelled,
        .ctx = L,
    };
    return claw_png_write(&config, bytes);
}

esp_err_t lua_image_png_write(lua_State *L, const char *path, const lua_image_source_t *source, size_t *bytes)
{
    *bytes = 0;
    if (!png_dimensions_valid(source->width, source->height)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }

    claw_lua_buffer_handle_t row = claw_lua_buffer_new(L);
    esp_err_t err = claw_lua_buffer_resize(row, (size_t)source->width * SIM_PNG_RGB_CHANNELS + 6);
    if (err == ESP_OK) {
        lua_image_format_t format = source->format;
        if (format == LUA_IMAGE_FORMAT_JPEG || format == LUA_IMAGE_FORMAT_MJPEG) {
            format = LUA_IMAGE_FORMAT_RGB565LE;
        } else if ((format == LUA_IMAGE_FORMAT_YUYV || format == LUA_IMAGE_FORMAT_UYVY) && (source->width & 1) != 0) {
            format = LUA_IMAGE_FORMAT_BGR888;
        }

        lua_image_view_t view = {0};
        err = lua_image_convert_view(L, source, format, &view);
        if (err == ESP_OK) {
            err = png_encode(path, &view, row, L, bytes);
        }
        lua_image_release_view(&view);
    }
    claw_lua_buffer_release(row);
    lua_pop(L, 1);
    return err;
}
