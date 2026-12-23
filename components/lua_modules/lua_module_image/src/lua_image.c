/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "claw_lua_module.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "lua_image_frame.h"
#include "lua_image_format.h"
#include "lua_image_jpeg.h"
#include "lua_image_png.h"
#include "lua_image_ppa.h"
#include "lua_image_resize.h"
#include "lua_image_transform.h"

#define LUA_MODULE_IMAGE_NAME "image"
#define LUA_IMAGE_MAX_FILE_BYTES (4U * 1024U * 1024U)
#define PNG_DEFAULT_LEVEL 3
#define PNG_MAX_LEVEL 9
#define MAX_RGB_COLOR 0xFFFFFF

static const char *TAG = "image";
static const lua_image_color_opts_t KEEP_COLORS = {0};

typedef enum {
    LUA_IMAGE_FILE_FORMAT_UNKNOWN,
    LUA_IMAGE_FILE_FORMAT_JPEG,
    LUA_IMAGE_FILE_FORMAT_PNG,
} lua_image_file_format_t;

static bool lua_image_has_suffix_ci(const char *path, const char *suffix)
{
    size_t path_len;
    size_t suffix_len;

    if (path == NULL || suffix == NULL) {
        return false;
    }
    path_len = strlen(path);
    suffix_len = strlen(suffix);
    if (path_len < suffix_len) {
        return false;
    }
    path += path_len - suffix_len;
    for (size_t i = 0; i < suffix_len; i++) {
        if (tolower((unsigned char)path[i]) != tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static lua_image_file_format_t lua_image_guess_file_format(const char *path)
{
    if (lua_image_has_suffix_ci(path, ".jpg") || lua_image_has_suffix_ci(path, ".jpeg")) {
        return LUA_IMAGE_FILE_FORMAT_JPEG;
    }
    if (lua_image_has_suffix_ci(path, ".png")) {
        return LUA_IMAGE_FILE_FORMAT_PNG;
    }
    return LUA_IMAGE_FILE_FORMAT_UNKNOWN;
}

static bool lua_image_check_format_value(lua_Integer value, lua_image_format_t *out)
{
    if (value < LUA_IMAGE_FORMAT_RGB565LE || value >= LUA_IMAGE_FORMAT_COUNT) {
        return false;
    }
    *out = (lua_image_format_t)value;
    return true;
}

static void lua_image_set_format_constant(lua_State *L, const char *name, lua_image_format_t format)
{
    lua_pushinteger(L, (lua_Integer)format);
    lua_setfield(L, -2, name);
}

static void lua_image_set_format_constants(lua_State *L)
{
    lua_image_set_format_constant(L, "RGB565", LUA_IMAGE_FORMAT_RGB565LE);
    lua_image_set_format_constant(L, "RGB565_BE", LUA_IMAGE_FORMAT_RGB565BE);
    lua_image_set_format_constant(L, "RGB888", LUA_IMAGE_FORMAT_RGB888);
    lua_image_set_format_constant(L, "RGBA8888", LUA_IMAGE_FORMAT_RGBA8888);
    lua_image_set_format_constant(L, "BGR888", LUA_IMAGE_FORMAT_BGR888);
    lua_image_set_format_constant(L, "GRAY8", LUA_IMAGE_FORMAT_GRAY8);
    lua_image_set_format_constant(L, "YUYV", LUA_IMAGE_FORMAT_YUYV);
    lua_image_set_format_constant(L, "UYVY", LUA_IMAGE_FORMAT_UYVY);
    lua_image_set_format_constant(L, "JPEG", LUA_IMAGE_FORMAT_JPEG);
    lua_image_set_format_constant(L, "MJPEG", LUA_IMAGE_FORMAT_MJPEG);
}

static bool lua_image_resize_parse_filter(const char *name, lua_image_resize_filter_t *out)
{
    if (strcmp(name, "nearest") == 0) {
        *out = LUA_IMAGE_RESIZE_FILTER_NEAREST;
        return true;
    }
    if (strcmp(name, "bilinear") == 0) {
        *out = LUA_IMAGE_RESIZE_FILTER_BILINEAR;
        return true;
    }
    return false;
}

static lua_image_resize_filter_t lua_image_check_filter(lua_State *L, int opts, const char *name)
{
    lua_image_resize_filter_t filter = LUA_IMAGE_RESIZE_FILTER_BILINEAR;

    lua_getfield(L, opts, "filter");
    if (!lua_isnil(L, -1)) {
        const char *filter_name = luaL_checkstring(L, -1);
        if (!lua_image_resize_parse_filter(filter_name, &filter)) {
            luaL_error(L, "%s unsupported filter: %s", name, filter_name);
        }
    }
    lua_pop(L, 1);
    return filter;
}

static int lua_image_opt_int(lua_State *L, int opts, const char *field, int fallback, const char *name)
{
    int isnum = 0;
    lua_getfield(L, opts, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    lua_Integer value = lua_tointegerx(L, -1, &isnum);
    if (!isnum || (lua_Integer)(int)value != value) {
        return luaL_error(L, "%s opts.%s must be an integer", name, field);
    }
    lua_pop(L, 1);
    return (int)value;
}

static bool lua_image_opt_bool(lua_State *L, int opts, const char *field, bool fallback, const char *name)
{
    lua_getfield(L, opts, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    if (!lua_isboolean(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "%s opts.%s must be a boolean", name, field);
    }
    bool value = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return value;
}

static int lua_image_normalize_angle(lua_State *L, lua_Integer angle, const char *name)
{
    if (angle % 90 != 0) {
        return luaL_error(L, "%s angle must be a multiple of 90, got %I", name, (LUAI_UACINT)angle);
    }
    return (int)((angle % 360 + 360) % 360);
}

static void lua_image_parse_rect(lua_State *L, int table_idx, int width, int height, const char *name, lua_image_rect_t *rect)
{
    int abs_idx = lua_absindex(L, table_idx);
    luaL_checktype(L, abs_idx, LUA_TTABLE);
    rect->x = lua_image_opt_int(L, abs_idx, "x", 0, name);
    rect->y = lua_image_opt_int(L, abs_idx, "y", 0, name);
    rect->width = lua_image_opt_int(L, abs_idx, "width", 0, name);
    rect->height = lua_image_opt_int(L, abs_idx, "height", 0, name);
    if (rect->width <= 0 || rect->height <= 0) {
        luaL_error(L, "%s width/height must be positive", name);
    }
    if (rect->x < 0 || rect->y < 0 || rect->x > width - rect->width || rect->y > height - rect->height) {
        luaL_error(L, "%s rectangle %d,%d %dx%d is outside the %dx%d frame", name, rect->x, rect->y, rect->width, rect->height,
                   width, height);
    }
}

static bool is_rgb565(lua_image_format_t format)
{
    return format == LUA_IMAGE_FORMAT_RGB565LE || format == LUA_IMAGE_FORMAT_RGB565BE;
}

static bool read_background(lua_State *L, int opts, lua_image_color_opts_t *color)
{
    color->has_background = lua_getfield(L, opts, "background") != LUA_TNIL;
    lua_Integer rgb = lua_tointeger(L, -1);
    bool valid = !color->has_background || (lua_isinteger(L, -1) && rgb >= 0 && rgb <= MAX_RGB_COLOR);
    lua_pop(L, 1);
    if (valid) {
        color->background = (uint32_t)rgb;
    }
    return valid;
}

static lua_image_color_opts_t color_options(lua_State *L, int opts, lua_image_format_t source, lua_image_format_t target,
                                            const char *name)
{
    lua_image_color_opts_t color = {0};
    if (opts) {
        if (!read_background(L, opts, &color) ||
                (color.has_background && (target == LUA_IMAGE_FORMAT_RGBA8888 || !lua_image_format_is_pixel(target)))) {
            luaL_error(L, "%s background must be a 0xRRGGBB integer for opaque pixel output", name);
        }
        // Opaque inputs need no compositing, even if the caller provided a fallback color.
        color.has_background = color.has_background && source == LUA_IMAGE_FORMAT_RGBA8888;
        color.dither = lua_image_opt_bool(L, opts, "dither", false, name);
        if (color.dither && !is_rgb565(target)) {
            luaL_error(L, "%s dither requires RGB565 or RGB565_BE output", name);
        }
        color.dither = color.dither && !is_rgb565(source);
    }
    if (source == LUA_IMAGE_FORMAT_RGBA8888 && target != LUA_IMAGE_FORMAT_RGBA8888 && !color.has_background) {
        luaL_error(L, "%s requires background = 0xRRGGBB to flatten RGBA", name);
    }
    return color;
}

static esp_err_t transform_pixels(lua_State *L, const lua_image_source_t *src, const lua_image_ppa_srm_t *op,
                                  lua_image_resize_filter_t filter, const lua_image_color_opts_t *color, lua_image_view_t *out)
{
    bool swap = op->angle == 90 || op->angle == 270;
    int width = swap ? op->dst_height : op->dst_width;
    int height = swap ? op->dst_width : op->dst_height;
    bool scaled = width != op->crop.width || height != op->crop.height;
    bool allow_ppa = !color->dither && (!scaled || filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR);
    if (allow_ppa) {
        esp_err_t err = lua_image_ppa_srm(L, src, op, out);
        if (err == ESP_OK || err == ESP_ERR_NO_MEM) {
            return err;
        }
    }

    // Decode compressed inputs only for this operation. Keep full precision until
    // the last sample unless the caller explicitly chose the fast 565 path.
    lua_image_view_t decoded = {0};
    lua_image_source_t pixels = *src;
    if (!lua_image_format_is_pixel(src->format)) {
        lua_image_format_t format = is_rgb565(op->dst_format) && !color->dither ?
                                    LUA_IMAGE_FORMAT_RGB565LE : LUA_IMAGE_FORMAT_RGB888;
        /* Match image.convert(): packed YUV already contains the requested luma. */
        if (op->dst_format == LUA_IMAGE_FORMAT_GRAY8 && (src->format == LUA_IMAGE_FORMAT_YUYV || src->format == LUA_IMAGE_FORMAT_UYVY)) {
            format = LUA_IMAGE_FORMAT_GRAY8;
        }
        esp_err_t err = lua_image_convert_view(L, src, format, &decoded);
        if (err != ESP_OK) {
            lua_image_release_view(&decoded);
            return err;
        }
        pixels.data = decoded.data;
        pixels.bytes = decoded.bytes;
        pixels.width = decoded.width;
        pixels.height = decoded.height;
        pixels.format = decoded.format;
        if (allow_ppa) {
            err = lua_image_ppa_srm(L, &pixels, op, out);
            if (err == ESP_OK || err == ESP_ERR_NO_MEM) {
                lua_image_release_view(&decoded);
                return err;
            }
        }
    }
    esp_err_t err = lua_image_transform_pixels(L, &pixels, &op->crop, width, height, op->angle, op->flip_x, op->flip_y,
                                               filter, op->dst_format, color, out);
    lua_image_release_view(&decoded);
    return err;
}

static int push_transform(lua_State *L, const lua_image_input_t *input, const lua_image_ppa_srm_t *op,
                          lua_image_resize_filter_t filter, const lua_image_color_opts_t *color, const char *name)
{
    if (op->dst_width <= 0 || op->dst_height <= 0) {
        return luaL_error(L, "%s width/height must be positive", name);
    }
    if ((size_t)op->dst_width > LUA_IMAGE_MAX_PIXELS / (size_t)op->dst_height) {
        return luaL_error(L, "%s output dimensions exceed pixel limit", name);
    }
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    lua_image_view_t output = {0};
    esp_err_t err = transform_pixels(L, &input->pixels, op, filter, color, &output);
    if (err == ESP_OK) {
        err = lua_image_adopt_view(frame, &output, input->timestamp_us);
    } else {
        lua_image_release_view(&output);
    }
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
        return luaL_error(L, "%s failed: %s", name, esp_err_to_name(err));
    }
    return 1;
}

static int lua_module_image_convert(lua_State *L)
{
    lua_image_format_t format;
    if (!lua_image_check_format_value(luaL_checkinteger(L, 2), &format)) {
        return luaL_error(L, "image.convert invalid format constant");
    }
    int opts = lua_isnoneornil(L, 3) ? 0 : 3;
    if (opts) {
        luaL_checktype(L, opts, LUA_TTABLE);
    }
    lua_image_input_t input;
    if (!lua_image_pin_input(L, 1, &input)) {
        return luaL_error(L, "image.convert source frame is released");
    }
    lua_image_color_opts_t color = color_options(L, opts, input.pixels.format, format, "image.convert");
    if (!color.dither && !color.has_background) {
        return lua_image_convert_frame(L, &input, format);
    }
    // A matte or dithering changes the pixels, so never put this result in the format cache.
    const lua_image_ppa_srm_t op = {
        .crop = {.width = input.pixels.width, .height = input.pixels.height},
        .dst_width = input.pixels.width, .dst_height = input.pixels.height, .dst_format = format,
    };
    return push_transform(L, &input, &op, LUA_IMAGE_RESIZE_FILTER_NEAREST, &color, "image.convert");
}

static lua_image_ppa_srm_t geometry_input(lua_State *L, lua_image_input_t *input, const char *name)
{
    luaL_checkany(L, 2);
    if (!lua_image_pin_input(L, 1, input)) {
        luaL_error(L, "%s source frame is released", name);
    }
    const lua_image_source_t *src = &input->pixels;
    return (lua_image_ppa_srm_t) {
        .crop = {.width = src->width, .height = src->height},
        .dst_width = src->width, .dst_height = src->height,
        .dst_format = lua_image_format_is_pixel(src->format) ? src->format : LUA_IMAGE_FORMAT_RGB888,
    };
}

static void use_rotated_crop_size(lua_image_ppa_srm_t *op)
{
    bool swap = op->angle == 90 || op->angle == 270;
    op->dst_width = swap ? op->crop.height : op->crop.width;
    op->dst_height = swap ? op->crop.width : op->crop.height;
}

static int lua_module_image_resize(lua_State *L)
{
    const char *name = "image.resize";
    lua_image_input_t input;
    lua_image_ppa_srm_t op = geometry_input(L, &input, name);
    luaL_checktype(L, 2, LUA_TTABLE);
    op.dst_width = lua_image_opt_int(L, 2, "width", 0, name);
    op.dst_height = lua_image_opt_int(L, 2, "height", 0, name);
    return push_transform(L, &input, &op, lua_image_check_filter(L, 2, name), &KEEP_COLORS, name);
}

static int lua_module_image_crop(lua_State *L)
{
    const char *name = "image.crop";
    lua_image_input_t input;
    lua_image_ppa_srm_t op = geometry_input(L, &input, name);
    lua_image_parse_rect(L, 2, input.pixels.width, input.pixels.height, name, &op.crop);
    use_rotated_crop_size(&op);
    return push_transform(L, &input, &op, LUA_IMAGE_RESIZE_FILTER_NEAREST, &KEEP_COLORS, name);
}

static int lua_module_image_rotate(lua_State *L)
{
    const char *name = "image.rotate";
    lua_image_input_t input;
    lua_image_ppa_srm_t op = geometry_input(L, &input, name);
    op.angle = lua_image_normalize_angle(L, luaL_checkinteger(L, 2), name);
    use_rotated_crop_size(&op);
    return push_transform(L, &input, &op, LUA_IMAGE_RESIZE_FILTER_NEAREST, &KEEP_COLORS, name);
}

static int lua_module_image_flip(lua_State *L)
{
    const char *name = "image.flip";
    lua_image_input_t input;
    lua_image_ppa_srm_t op = geometry_input(L, &input, name);
    const char *mode = luaL_checkstring(L, 2);
    op.flip_x = !strcmp(mode, "horizontal") || !strcmp(mode, "both");
    op.flip_y = !strcmp(mode, "vertical") || !strcmp(mode, "both");
    if (!op.flip_x && !op.flip_y) {
        return luaL_error(L, "%s unsupported mode: %s", name, mode);
    }
    return push_transform(L, &input, &op, LUA_IMAGE_RESIZE_FILTER_NEAREST, &KEEP_COLORS, name);
}

static int lua_module_image_transform(lua_State *L)
{
    const char *name = "image.transform";
    lua_image_input_t input;
    lua_image_ppa_srm_t op = geometry_input(L, &input, name);
    luaL_checktype(L, 2, LUA_TTABLE);
    int value = lua_image_opt_int(L, 2, "format", op.dst_format, name);
    if (!lua_image_check_format_value(value, &op.dst_format) || !lua_image_format_is_pixel(op.dst_format)) {
        return luaL_error(L, "%s requires a decoded RGB, RGBA or gray output format", name);
    }
    if (lua_getfield(L, 2, "crop") != LUA_TNIL) {
        lua_image_parse_rect(L, -1, input.pixels.width, input.pixels.height, name, &op.crop);
    }
    lua_pop(L, 1);
    op.angle = lua_image_normalize_angle(L, lua_image_opt_int(L, 2, "rotate", 0, name), name);
    op.flip_x = lua_image_opt_bool(L, 2, "flip_x", false, name);
    op.flip_y = lua_image_opt_bool(L, 2, "flip_y", false, name);

    /* Width and height describe the final frame, after rotation. */
    bool has_width = lua_getfield(L, 2, "width") != LUA_TNIL;
    bool has_height = lua_getfield(L, 2, "height") != LUA_TNIL;
    lua_pop(L, 2);
    if (has_width != has_height) {
        return luaL_error(L, "%s width and height must be provided together", name);
    }
    if (has_width) {
        op.dst_width = lua_image_opt_int(L, 2, "width", 0, name);
        op.dst_height = lua_image_opt_int(L, 2, "height", 0, name);
    } else {
        use_rotated_crop_size(&op);
    }
    lua_image_color_opts_t color = color_options(L, 2, input.pixels.format, op.dst_format, name);
    return push_transform(L, &input, &op, lua_image_check_filter(L, 2, name), &color, name);
}

static int lua_image_load_png(lua_State *L, const char *path, size_t path_length)
{
    if (strlen(path) != path_length || !claw_lua_runtime_path_access(L, path, false, false)) {
        return luaL_error(L, "image.load_file PNG path is not readable: %s", path);
    }

    // Reserve the Lua userdata before allocating the native pixel buffer.
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    lua_image_view_t view = {0};
    esp_err_t err = lua_image_png_read(L, path, &view);
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
        return luaL_error(L, "image.load_file PNG decode failed for %s: %s", path, esp_err_to_name(err));
    }

    err = lua_image_adopt_view(frame, &view, 0);
    if (err != ESP_OK) {
        return luaL_error(L, "image.load_file PNG frame creation failed: %s", esp_err_to_name(err));
    }
    return 1;
}

/* image.load_file(path) loads an owned image.frame. */
static int lua_module_image_load_file(lua_State *L)
{
    size_t path_length;
    const char *path = luaL_checklstring(L, 1, &path_length);
    lua_image_file_format_t format = lua_image_guess_file_format(path);
    FILE *file = NULL;
    long file_size = 0;
    uint8_t *data = NULL;
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_io_t io = {0};
    jpeg_dec_header_info_t header = {0};
    jpeg_error_t jpeg_err;
    esp_err_t err;

    if (format == LUA_IMAGE_FILE_FORMAT_PNG) {
        return lua_image_load_png(L, path, path_length);
    }
    if (format != LUA_IMAGE_FILE_FORMAT_JPEG) {
        return luaL_error(L, "image.load_file unsupported image file suffix: %s", path);
    }
    if (strlen(path) != path_length || !claw_lua_runtime_path_access(L, path, false, false)) {
        return luaL_error(L, "image.load_file JPEG path is not readable: %s", path);
    }
    // Reserve the Lua userdata before opening the file or allocating its buffer.
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);

    file = fopen(path, "rb");
    if (file == NULL) {
        return luaL_error(L, "image.load_file failed to open %s: errno=%d", path, errno);
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return luaL_error(L, "image.load_file seek failed for %s", path);
    }
    file_size = ftell(file);
    if (file_size <= 0 || file_size > INT_MAX || (unsigned long)file_size > LUA_IMAGE_MAX_FILE_BYTES) {
        ESP_LOGE(TAG, "image.load_file invalid file size: %ld bytes (limit=%u)", file_size, (unsigned)LUA_IMAGE_MAX_FILE_BYTES);
        fclose(file);
        return luaL_error(L, "image.load_file invalid file size for %s", path);
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return luaL_error(L, "image.load_file seek failed for %s", path);
    }

    data = lua_image_alloc_pixels(L, (size_t)file_size);
    if (data == NULL) {
        ESP_LOGE(TAG, "image.load_file file buffer alloc failed: %u bytes", (unsigned)file_size);
        fclose(file);
        return luaL_error(L, "image.load_file no memory");
    }
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        free(data);
        data = NULL;
        fclose(file);
        return luaL_error(L, "image.load_file read failed for %s", path);
    }
    fclose(file);

    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_err = jpeg_dec_open(&config, &decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_open failed while loading file: %d", jpeg_err);
        free(data);
        data = NULL;
        return luaL_error(L, "image.load_file decoder open failed");
    }
    io.inbuf = data;
    io.inbuf_len = (int)file_size;
    jpeg_err = jpeg_dec_parse_header(decoder, &io, &header);
    jpeg_dec_close(decoder);
    if (jpeg_err != JPEG_ERR_OK || header.width == 0 || header.height == 0) {
        ESP_LOGE(TAG, "image.load_file invalid JPEG header: err=%d size=%ux%u", jpeg_err, (unsigned)header.width, (unsigned)header.height);
        free(data);
        data = NULL;
        return luaL_error(L, "image.load_file invalid JPEG file: %s", path);
    }
    if ((size_t)header.width > SIZE_MAX / (size_t)header.height ||
            (size_t)header.width * (size_t)header.height > LUA_IMAGE_MAX_PIXELS) {
        ESP_LOGE(TAG, "image.load_file JPEG exceeds pixel limit: %ux%u (limit=%u)",
                 (unsigned)header.width, (unsigned)header.height, (unsigned)LUA_IMAGE_MAX_PIXELS);
        free(data);
        data = NULL;
        return luaL_error(L, "image.load_file invalid JPEG file: %s", path);
    }

    lua_image_view_t view = {
        .data = data, .bytes = (size_t)file_size, .width = header.width, .height = header.height,
        .format = LUA_IMAGE_FORMAT_JPEG, .owned = true,
    };
    err = lua_image_adopt_view(frame, &view, 0);
    data = NULL;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "JPEG file frame creation failed: %s", esp_err_to_name(err));
        return luaL_error(L, "image.load_file failed: %s", esp_err_to_name(err));
    }
    return 1;
}

static const char *lua_image_save_error_code(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NO_MEM:
        return "no_memory";
    case ESP_ERR_INVALID_SIZE:
        return "too_large";
    case ESP_ERR_NOT_FINISHED:
        return "cancelled";
    case ESP_ERR_NOT_SUPPORTED:
        return "not_supported";
    default:
        return "write_failed";
    }
}

/* image.save_file(path, frame) writes the frame in the format implied by the suffix, replacing any existing file. */
static int lua_module_image_save_file(lua_State *L)
{
    size_t path_length;
    const char *path = luaL_checklstring(L, 1, &path_length);
    int opts = lua_isnoneornil(L, 3) ? 0 : 3;
    if (opts) {
        luaL_checktype(L, opts, LUA_TTABLE);
    }
    lua_image_file_format_t format = lua_image_guess_file_format(path);
    if (strlen(path) != path_length || format == LUA_IMAGE_FILE_FORMAT_UNKNOWN) {
        return claw_lua_module_error(L, "invalid_args", "image path must end in .png, .jpg or .jpeg");
    }
    if (!claw_lua_runtime_path_access(L, path, true, false)) {
        return claw_lua_module_error(L, "path_denied", "image path is not writable");
    }
    lua_image_input_t input;
    if (!lua_image_pin_input(L, 2, &input)) {
        return claw_lua_module_error(L, "invalid_state", "image.frame is already released");
    }
    const lua_image_source_t *source = &input.pixels;
    lua_image_color_opts_t color = {0};
    int compression = PNG_DEFAULT_LEVEL;
    if (opts) {
        if (!read_background(L, opts, &color) || (color.has_background && format != LUA_IMAGE_FILE_FORMAT_JPEG)) {
            return claw_lua_module_error(L, "invalid_args", "background must be a 0xRRGGBB integer for JPEG output");
        }
        if (lua_getfield(L, opts, "dither") != LUA_TNIL) {
            return claw_lua_module_error(L, "invalid_args", "dither is only available when converting to RGB565");
        }
        lua_pop(L, 1);
        if (lua_getfield(L, opts, "compression") != LUA_TNIL) {
            lua_Integer level = lua_tointeger(L, -1);
            if (format != LUA_IMAGE_FILE_FORMAT_PNG || !lua_isinteger(L, -1) || level < 0 || level > PNG_MAX_LEVEL) {
                return claw_lua_module_error(L, "invalid_args", "compression must be an integer in 0..9 for PNG output");
            }
            compression = (int)level;
        }
        lua_pop(L, 1);
    }
    if (format == LUA_IMAGE_FILE_FORMAT_JPEG && source->format == LUA_IMAGE_FORMAT_RGBA8888 && !color.has_background) {
        return claw_lua_module_error(L, "invalid_args", "saving RGBA as JPEG requires background = 0xRRGGBB");
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        return claw_lua_module_error(L, "write_failed", strerror(errno));
    }
    size_t bytes = 0;
    esp_err_t err = format == LUA_IMAGE_FILE_FORMAT_PNG ? lua_image_png_write(L, path, source, compression, &bytes) :
                    lua_image_jpeg_write(L, path, source, &color, &bytes);
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
        return claw_lua_module_error(L, lua_image_save_error_code(err), esp_err_to_name(err));
    }
    lua_createtable(L, 0, 5);
    lua_pushstring(L, path);
    lua_setfield(L, -2, "path");
    lua_pushstring(L, format == LUA_IMAGE_FILE_FORMAT_PNG ? "image/png" : "image/jpeg");
    lua_setfield(L, -2, "mime_type");
    lua_pushinteger(L, source->width);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, source->height);
    lua_setfield(L, -2, "height");
    lua_pushinteger(L, (lua_Integer)bytes);
    lua_setfield(L, -2, "bytes");
    return 1;
}

int luaopen_image(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"convert", lua_module_image_convert},
        {"resize", lua_module_image_resize},
        {"crop", lua_module_image_crop},
        {"rotate", lua_module_image_rotate},
        {"flip", lua_module_image_flip},
        {"transform", lua_module_image_transform},
        {"load_file", lua_module_image_load_file},
        {"save_file", lua_module_image_save_file},
        {"receive_frame", lua_image_receive_frame},
        {NULL, NULL},
    };

    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    lua_image_set_format_constants(L);
    return 1;
}

esp_err_t lua_module_image_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, LUA_MODULE_IMAGE_NAME, luaopen_image, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_image_desc, "image", lua_module_image_register);
