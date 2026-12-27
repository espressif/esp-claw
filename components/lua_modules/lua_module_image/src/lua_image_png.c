/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_png.h"

#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "claw_lua_module.h"
#include "claw_utils_file.h"
#include "png.h"

#define PNG_MAX_FILE_BYTES (8U * 1024U * 1024U)
#define PNG_MAX_DIMENSION 4096U
#define PNG_RGB_CHANNELS 3U
#define PNG_WINDOW_BITS 12
#define PNG_MEM_LEVEL 4
#define PNG_MAX_COMPRESSION 9

// The caller owns this state outside the setjmp frame, including any partially allocated pixels.
typedef struct {
    lua_State *L;
    FILE *file;
    size_t remaining;
    png_structp png;
    png_infop info;
    uint8_t *pixels;
    esp_err_t error;
} png_io_t;

static bool png_dimensions_valid(uint32_t width, uint32_t height)
{
    return width > 0 && width <= PNG_MAX_DIMENSION && height > 0 && height <= PNG_MAX_DIMENSION &&
           width <= LUA_IMAGE_MAX_PIXELS / height;
}

static png_voidp png_io_alloc(png_structp png, png_alloc_size_t size)
{
    png_io_t *io = png_get_mem_ptr(png);
    void *ptr = lua_image_alloc_pixels(io->L, size);
    if (ptr == NULL) {
        io->error = ESP_ERR_NO_MEM;
    }
    return ptr;
}

static void png_io_free(png_structp png, png_voidp ptr)
{
    (void)png;
    free(ptr);
}

static void png_io_error(png_structp png, png_const_charp message)
{
    (void)message;
    png_longjmp(png, 1);
}

static void png_io_warning(png_structp png, png_const_charp message)
{
    (void)png;
    (void)message;
}

static void png_check_stop(png_io_t *io)
{
    if (claw_lua_runtime_stop_requested(io->L)) {
        io->error = ESP_ERR_NOT_FINISHED;
        png_error(io->png, "cancelled");
    }
}

static void png_io_read(png_structp png, png_bytep data, png_size_t length)
{
    png_io_t *io = png_get_io_ptr(png);
    png_check_stop(io);
    if (length > io->remaining || fread(data, 1, length, io->file) != length) {
        io->error = ferror(io->file) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
        png_error(png, "short PNG read");
    }
    io->remaining -= length;
}

static lua_image_format_t png_set_read_format(png_structp png, png_infop info)
{
    png_byte color = png_get_color_type(png, info);
    png_byte depth = png_get_bit_depth(png, info);
    bool transparent = png_get_valid(png, info, PNG_INFO_tRNS) != 0;
    bool alpha = (color & PNG_COLOR_MASK_ALPHA) != 0 || transparent;
    if (color == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png);
    }
    if (transparent) {
        png_set_tRNS_to_alpha(png);
    }
    if (depth == 16) {
        png_set_scale_16(png);
    }
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA) {
        if (depth < 8) {
            png_set_expand_gray_1_2_4_to_8(png);
        }
        if (!alpha) {
            return LUA_IMAGE_FORMAT_GRAY8;
        }
        png_set_gray_to_rgb(png);
    }
    return alpha ? LUA_IMAGE_FORMAT_RGBA8888 : LUA_IMAGE_FORMAT_RGB888;
}

static esp_err_t png_decode(png_io_t *io, lua_image_view_t *out)
{
    png_structp png = png_create_read_struct_2(PNG_LIBPNG_VER_STRING, NULL, png_io_error, png_io_warning, io, png_io_alloc, png_io_free);
    if (png == NULL) {
        return ESP_ERR_NO_MEM;
    }
    io->png = png;
    if (setjmp(png_jmpbuf(png))) {
        return io->error;
    }
    io->info = png_create_info_struct(png);
    if (io->info == NULL) {
        return ESP_ERR_NO_MEM;
    }

    png_set_read_fn(png, io, png_io_read);
    png_set_user_limits(png, PNG_MAX_DIMENSION, PNG_MAX_DIMENSION);
    // libpng checks IEND using the ancillary CRC policy.
    png_set_crc_action(png, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
    // Decode pixel data and tRNS without inflating unused text or color profiles.
    png_set_keep_unknown_chunks(png, PNG_HANDLE_CHUNK_NEVER, NULL, -1);
    png_read_info(png, io->info);

    png_uint_32 width = png_get_image_width(png, io->info);
    png_uint_32 height = png_get_image_height(png, io->info);
    if (!png_dimensions_valid(width, height)) {
        return ESP_ERR_INVALID_SIZE;
    }
    lua_image_format_t format = png_set_read_format(png, io->info);
    int passes = png_set_interlace_handling(png);
    png_read_update_info(png, io->info);
    size_t stride = (size_t)width * lua_image_format_bytes_per_pixel(format);
    if (png_get_rowbytes(png, io->info) != stride) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t bytes = stride * height;
    io->pixels = lua_image_alloc_pixels(io->L, bytes);
    if (io->pixels == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (passes > 1) {
        memset(io->pixels, 0, bytes);
    }
    for (int pass = 0; pass < passes; ++pass) {
        for (png_uint_32 row = 0; row < height; ++row) {
            png_check_stop(io);
            png_read_row(png, io->pixels + row * stride, NULL);
        }
    }
    png_read_end(png, NULL);
    png_check_stop(io);

    *out = (lua_image_view_t) {
        .data = io->pixels,
        .bytes = bytes,
        .width = (int)width,
        .height = (int)height,
        .format = format,
        .owned = true,
    };
    strlcpy(out->source_format, lua_image_format_fourcc(format), sizeof(out->source_format));
    io->pixels = NULL;
    return ESP_OK;
}

esp_err_t lua_image_png_read(lua_State *L, const char *path, lua_image_view_t *out)
{
    if (out == NULL || path == NULL || L == NULL) {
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
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return ESP_FAIL;
    }
    if (size == 0 || (unsigned long)size > PNG_MAX_FILE_BYTES) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }

    png_io_t io = {.L = L, .file = file, .remaining = (size_t)size, .error = ESP_ERR_INVALID_RESPONSE};
    esp_err_t err = png_decode(&io, out);
    png_destroy_read_struct(&io.png, &io.info, NULL);
    free(io.pixels);
    io.pixels = NULL;
    if (fclose(file) != 0 && err == ESP_OK) {
        lua_image_release_view(out);
        err = ESP_FAIL;
    }
    return err;
}

static void png_io_write(png_structp png, png_bytep data, png_size_t length)
{
    png_io_t *io = png_get_io_ptr(png);
    png_check_stop(io);
    if (length > io->remaining) {
        io->error = ESP_ERR_INVALID_SIZE;
        png_error(png, "PNG size limit exceeded");
    }
    if (fwrite(data, 1, length, io->file) != length) {
        io->error = ESP_FAIL;
        png_error(png, "short PNG write");
    }
    io->remaining -= length;
}

static void png_io_flush(png_structp png)
{
    png_io_t *io = png_get_io_ptr(png);
    if (fflush(io->file) != 0) {
        io->error = ESP_FAIL;
        png_error(png, "PNG flush failed");
    }
}

static void png_rgb_row(const lua_image_view_t *view, int y, uint8_t *row)
{
    size_t start = (size_t)y * view->width;
    size_t count = (size_t)view->width * view->height;
    for (int x = 0; x < view->width; ++x) {
        size_t i = start + x;
        uint8_t *rgb = row + x * PNG_RGB_CHANNELS;
        if (view->format == LUA_IMAGE_FORMAT_RGB565LE || view->format == LUA_IMAGE_FORMAT_RGB565BE) {
            uint8_t rgba[4];
            lua_image_unpack_pixel(view->data + i * 2, view->format, rgba);
            memcpy(rgb, rgba, PNG_RGB_CHANNELS);
            continue;
        }

        // Packed 4:2:2 pairs can cross odd-width rows. Repeat the previous pixel for an incomplete pair.
        if ((i & ~(size_t)1) + 1 >= count) {
            if (i == 0) {
                memset(rgb, 0, PNG_RGB_CHANNELS);
                continue;
            }
            --i;
        }
        const uint8_t *pair = view->data + (i & ~(size_t)1) * 2;
        bool yuyv = view->format == LUA_IMAGE_FORMAT_YUYV;
        uint8_t luma = pair[(i & 1) * 2 + (yuyv ? 0 : 1)];
        lua_image_yuv_to_rgb(luma, pair[yuyv ? 1 : 0], pair[yuyv ? 3 : 2], rgb);
    }
}

static esp_err_t png_encode(png_io_t *io, const lua_image_view_t *view, int compression)
{
    png_structp png = png_create_write_struct_2(PNG_LIBPNG_VER_STRING, NULL, png_io_error, png_io_warning, io, png_io_alloc, png_io_free);
    if (png == NULL) {
        return ESP_ERR_NO_MEM;
    }
    io->png = png;
    if (setjmp(png_jmpbuf(png))) {
        return io->error;
    }
    int color = PNG_COLOR_TYPE_RGB;
    switch (view->format) {
    case LUA_IMAGE_FORMAT_GRAY8:
        color = PNG_COLOR_TYPE_GRAY;
        break;
    case LUA_IMAGE_FORMAT_RGBA8888:
        color = PNG_COLOR_TYPE_RGBA;
        break;
    case LUA_IMAGE_FORMAT_RGB888:
    case LUA_IMAGE_FORMAT_BGR888:
        break;
    case LUA_IMAGE_FORMAT_RGB565LE:
    case LUA_IMAGE_FORMAT_RGB565BE:
    case LUA_IMAGE_FORMAT_YUYV:
    case LUA_IMAGE_FORMAT_UYVY:
        io->pixels = lua_image_alloc_pixels(io->L, (size_t)view->width * PNG_RGB_CHANNELS);
        if (io->pixels == NULL) {
            return ESP_ERR_NO_MEM;
        }
        break;
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }

    io->info = png_create_info_struct(png);
    if (io->info == NULL) {
        return ESP_ERR_NO_MEM;
    }
    png_set_write_fn(png, io, png_io_write, png_io_flush);
    png_set_IHDR(png, io->info, view->width, view->height, 8, color, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_BASE, PNG_FILTER_TYPE_BASE);
    // Bound zlib history and hash tables independently of the compression level.
    png_set_compression_window_bits(png, PNG_WINDOW_BITS);
    png_set_compression_mem_level(png, PNG_MEM_LEVEL);
    png_set_compression_level(png, compression);
    png_set_filter(png, PNG_FILTER_TYPE_BASE, compression == 0 ? PNG_FILTER_NONE : PNG_FILTER_NONE | PNG_FILTER_SUB | PNG_FILTER_UP);
    png_write_info(png, io->info);
    if (view->format == LUA_IMAGE_FORMAT_BGR888) {
        png_set_bgr(png);
    }

    size_t stride = (size_t)view->width * lua_image_format_bytes_per_pixel(view->format);
    for (int y = 0; y < view->height; ++y) {
        png_check_stop(io);
        const uint8_t *row = view->data + y * stride;
        if (io->pixels != NULL) {
            png_rgb_row(view, y, io->pixels);
            row = io->pixels;
        }
        png_write_row(png, row);
    }
    png_write_end(png, io->info);
    return ESP_OK;
}

static esp_err_t png_write_file(lua_State *L, const char *path, const lua_image_view_t *view, int compression, size_t *bytes)
{
    if (!png_dimensions_valid(view->width, view->height) ||
            (size_t)view->width * view->height * lua_image_format_bytes_per_pixel(view->format) > view->bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }
    FILE *file = claw_utils_file_create_exclusive(path);
    if (file == NULL) {
        return errno == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    png_io_t io = {.L = L, .file = file, .remaining = PNG_MAX_FILE_BYTES, .error = ESP_FAIL};
    esp_err_t err = png_encode(&io, view, compression);
    png_destroy_write_struct(&io.png, &io.info);
    free(io.pixels);
    io.pixels = NULL;
    if (err == ESP_OK && (fflush(file) != 0 || fsync(fileno(file)) != 0)) {
        err = ESP_FAIL;
    }
    if (fclose(file) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && claw_lua_runtime_stop_requested(L)) {
        err = ESP_ERR_NOT_FINISHED;
    }
    if (err != ESP_OK) {
        unlink(path);
        return err;
    }
    *bytes = PNG_MAX_FILE_BYTES - io.remaining;
    return ESP_OK;
}

esp_err_t lua_image_png_write(lua_State *L, const char *path, const lua_image_source_t *source, int compression, size_t *bytes)
{
    if (bytes == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *bytes = 0;
    if (L == NULL || path == NULL || source == NULL || compression < 0 || compression > PNG_MAX_COMPRESSION) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!png_dimensions_valid(source->width, source->height)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }

    lua_image_format_t format = source->format;
    if (format == LUA_IMAGE_FORMAT_JPEG || format == LUA_IMAGE_FORMAT_MJPEG) {
        format = LUA_IMAGE_FORMAT_RGB888;
    }
    lua_image_view_t view = {0};
    esp_err_t err = lua_image_convert_view(L, source, format, &view);
    if (err == ESP_OK) {
        err = png_write_file(L, path, &view, compression, bytes);
    }
    lua_image_release_view(&view);
    return err;
}
