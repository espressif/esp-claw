/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_png.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_png.h"
#include "png.h"

#define PNG_MAX_FILE_BYTES (8U * 1024U * 1024U)
#define PNG_MAX_DIMENSION 4096U
#define PNG_RGB_CHANNELS 3U

typedef struct {
    lua_State *L;
    FILE *file;
    size_t remaining;
    png_structp png;
    png_infop info;
    uint8_t *pixels;
    esp_err_t error;
} png_reader_t;

static bool png_dimensions_valid(uint32_t width, uint32_t height)
{
    return width > 0 && width <= PNG_MAX_DIMENSION && height > 0 && height <= PNG_MAX_DIMENSION &&
           width <= LUA_IMAGE_MAX_PIXELS / height;
}

static void png_reader_error(png_structp png, png_const_charp message)
{
    (void)message;
    png_longjmp(png, 1);
}

static void png_reader_warning(png_structp png, png_const_charp message)
{
    (void)png;
    (void)message;
}

static void png_reader_check_stop(png_reader_t *reader)
{
    if (claw_lua_runtime_stop_requested(reader->L)) {
        reader->error = ESP_ERR_NOT_FINISHED;
        png_error(reader->png, "cancelled");
    }
}

static void png_reader_read(png_structp png, png_bytep data, png_size_t length)
{
    png_reader_t *reader = png_get_io_ptr(png);
    png_reader_check_stop(reader);
    if (length > reader->remaining || fread(data, 1, length, reader->file) != length) {
        reader->error = ferror(reader->file) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
        png_error(png, "short PNG read");
    }
    reader->remaining -= length;
}

static esp_err_t png_decode(png_reader_t *reader, lua_image_view_t *out)
{
    reader->png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, png_reader_error, png_reader_warning);
    if (reader->png == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (setjmp(png_jmpbuf(reader->png))) {
        return reader->error;
    }
    reader->info = png_create_info_struct(reader->png);
    if (reader->info == NULL) {
        return ESP_ERR_NO_MEM;
    }

    png_set_read_fn(reader->png, reader, png_reader_read);
    png_set_user_limits(reader->png, PNG_MAX_DIMENSION, PNG_MAX_DIMENSION);
    // libpng checks IEND using the ancillary CRC policy.
    png_set_crc_action(reader->png, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
    // Decode pixel data without inflating unused text or color profiles.
    png_set_keep_unknown_chunks(reader->png, PNG_HANDLE_CHUNK_NEVER, NULL, -1);
    png_read_info(reader->png, reader->info);

    png_uint_32 width = png_get_image_width(reader->png, reader->info);
    png_uint_32 height = png_get_image_height(reader->png, reader->info);
    if (!png_dimensions_valid(width, height)) {
        return ESP_ERR_INVALID_SIZE;
    }

    png_byte color_type = png_get_color_type(reader->png, reader->info);
    png_byte bit_depth = png_get_bit_depth(reader->png, reader->info);
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(reader->png);
    }
    if (bit_depth == 16) {
        png_set_scale_16(reader->png);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        if (bit_depth < 8) {
            png_set_expand_gray_1_2_4_to_8(reader->png);
        }
        png_set_gray_to_rgb(reader->png);
    }
    png_set_strip_alpha(reader->png);
    int passes = png_set_interlace_handling(reader->png);
    png_read_update_info(reader->png, reader->info);

    size_t stride = (size_t)width * PNG_RGB_CHANNELS;
    if (png_get_rowbytes(reader->png, reader->info) != stride) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t bytes = stride * height;
    reader->pixels = lua_image_alloc_pixels(reader->L, bytes);
    if (reader->pixels == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memset(reader->pixels, 0, bytes);
    for (int pass = 0; pass < passes; ++pass) {
        for (png_uint_32 row = 0; row < height; ++row) {
            png_reader_check_stop(reader);
            png_read_row(reader->png, reader->pixels + row * stride, NULL);
        }
    }
    png_read_end(reader->png, NULL);
    png_reader_check_stop(reader);

    *out = (lua_image_view_t) {
        .data = reader->pixels,
        .bytes = bytes,
        .width = (int)width,
        .height = (int)height,
        .format = LUA_IMAGE_FORMAT_RGB888,
        .owned = true,
        .source_format = "RGB3",
    };
    return ESP_OK;
}

esp_err_t lua_image_png_read(lua_State *L, const char *path, lua_image_view_t *out)
{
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
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ESP_FAIL;
    }
    if (size == 0 || (unsigned long)size > PNG_MAX_FILE_BYTES) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }

    // Keep mutable state outside the setjmp frame so libpng errors can unwind it.
    png_reader_t *reader = calloc(1, sizeof(*reader));
    if (reader == NULL) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    reader->L = L;
    reader->file = file;
    reader->remaining = (size_t)size;
    reader->error = ESP_ERR_INVALID_RESPONSE;
    esp_err_t err = png_decode(reader, out);
    png_destroy_read_struct(&reader->png, &reader->info, NULL);
    if (fclose(file) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        free(reader->pixels);
        *out = (lua_image_view_t) {
            0
        };
    }
    free(reader);
    return err;
}

static bool png_write_cancelled(void *ctx)
{
    return claw_lua_runtime_stop_requested(ctx);
}

static esp_err_t png_encode(const char *path, const lua_image_view_t *view, claw_lua_buffer_handle_t row, lua_State *L,
                            size_t *bytes)
{
    claw_png_format_t format;
    size_t pixel_bytes = PNG_RGB_CHANNELS;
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
            (size_t)view->width * view->height * pixel_bytes > view->bytes) {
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
        .max_bytes = PNG_MAX_FILE_BYTES,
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
    // Stored DEFLATE block header and the PNG filter byte occupy six bytes.
    esp_err_t err = claw_lua_buffer_resize(row, (size_t)source->width * PNG_RGB_CHANNELS + 6);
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
