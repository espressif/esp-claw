/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_jpeg.h"

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

#include "claw_jpeg.h"
#include "claw_lua_module.h"
#include "claw_utils_file.h"

#define JPEG_MAX_FILE_BYTES (8U * 1024U * 1024U)

static bool jpeg_write_cancelled(void *ctx)
{
    return claw_lua_runtime_stop_requested(ctx);
}

static esp_err_t jpeg_store(const char *path, const lua_image_source_t *source, size_t *bytes)
{
    if (source->bytes > JPEG_MAX_FILE_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    FILE *file = claw_utils_file_create_exclusive(path);
    if (file == NULL) {
        return errno == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    esp_err_t err = fwrite(source->data, 1, source->bytes, file) == source->bytes ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK && (fflush(file) || fsync(fileno(file)))) {
        err = ESP_FAIL;
    }
    if (fclose(file) && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        unlink(path);
        return err;
    }
    *bytes = source->bytes;
    return ESP_OK;
}

static bool jpeg_format_info(lua_image_format_t format, int width, claw_jpeg_format_t *out_format, size_t *out_bpp)
{
    claw_jpeg_format_t mapped;
    size_t bpp = 2;
    switch (format) {
    case LUA_IMAGE_FORMAT_RGB565LE:
        mapped = CLAW_JPEG_RGB565LE;
        break;
    case LUA_IMAGE_FORMAT_RGB565BE:
        mapped = CLAW_JPEG_RGB565BE;
        break;
    case LUA_IMAGE_FORMAT_RGB888:
        mapped = CLAW_JPEG_RGB888;
        bpp = 3;
        break;
    case LUA_IMAGE_FORMAT_BGR888:
        mapped = CLAW_JPEG_BGR888;
        bpp = 3;
        break;
    case LUA_IMAGE_FORMAT_RGBA8888:
        mapped = CLAW_JPEG_RGBA8888;
        bpp = 4;
        break;
    case LUA_IMAGE_FORMAT_GRAY8:
        mapped = CLAW_JPEG_GRAY8;
        bpp = 1;
        break;
    case LUA_IMAGE_FORMAT_YUYV:
        if ((width & 1) != 0) {
            return false;
        }
        mapped = CLAW_JPEG_YUYV;
        break;
    case LUA_IMAGE_FORMAT_UYVY:
        if ((width & 1) != 0) {
            return false;
        }
        mapped = CLAW_JPEG_UYVY;
        break;
    default:
        return false;
    }
    if (out_format != NULL) {
        *out_format = mapped;
    }
    if (out_bpp != NULL) {
        *out_bpp = bpp;
    }
    return true;
}

static esp_err_t jpeg_encode(lua_State *L, claw_lua_buffer_handle_t work, const char *path, const lua_image_view_t *view,
                             const lua_image_color_opts_t *opts, size_t *bytes)
{
    claw_jpeg_format_t format = CLAW_JPEG_RGB565LE;
    size_t pixel_bytes = 0;
    if (!jpeg_format_info(view->format, view->width, &format, &pixel_bytes)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (view->width <= 0 || view->height <= 0 || (size_t)view->width > view->bytes / pixel_bytes / (size_t)view->height) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t work_bytes = claw_jpeg_work_bytes((uint32_t)view->width);
    if (!work_bytes || view->height > UINT16_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (claw_lua_buffer_resize(work, work_bytes) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    /* Flatten RGBA in the encoder's MCU strip, never in a second frame. */
    const claw_jpeg_config_t config = {
        .path = path, .pixels = view->data, .width = (uint32_t)view->width, .height = (uint32_t)view->height,
        .stride = (size_t)view->width * pixel_bytes, .format = format, .quality = LUA_IMAGE_JPEG_QUALITY,
        .background = opts && opts->has_background ? opts->background : 0,
        .work_buffer = claw_lua_buffer_data(work), .work_capacity = claw_lua_buffer_capacity(work),
        .max_bytes = JPEG_MAX_FILE_BYTES, .cancelled = jpeg_write_cancelled, .ctx = L,
    };
    return claw_jpeg_write(&config, bytes);
}

esp_err_t lua_image_jpeg_write(lua_State *L, const char *path, const lua_image_source_t *source, const lua_image_color_opts_t *opts, size_t *bytes)
{
    if (bytes == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *bytes = 0;
    if (L == NULL || path == NULL || source == NULL || source->data == NULL ||
            (source->format == LUA_IMAGE_FORMAT_RGBA8888 && (opts == NULL || !opts->has_background))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!source->bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }
    if (source->format == LUA_IMAGE_FORMAT_JPEG || source->format == LUA_IMAGE_FORMAT_MJPEG) {
        return jpeg_store(path, source, bytes);
    }
    lua_image_view_t view = {
        .data = source->data, .bytes = source->bytes, .width = source->width, .height = source->height,
        .format = source->format,
    };
    /* Create the Lua work buffer first: no Lua allocation may raise while an owned conversion is held. */
    claw_lua_buffer_handle_t work = claw_lua_buffer_new(L);
    esp_err_t err = ESP_OK;
    if (!jpeg_format_info(source->format, source->width, NULL, NULL)) {
        err = lua_image_convert_view(L, source, LUA_IMAGE_FORMAT_BGR888, &view);
    }
    if (err == ESP_OK) {
        err = jpeg_encode(L, work, path, &view, opts, bytes);
    }
    lua_image_release_view(&view);
    claw_lua_buffer_release(work);
    lua_pop(L, 1);
    return err;
}
