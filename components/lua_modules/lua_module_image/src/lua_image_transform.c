/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_transform.h"

#include <stdint.h>
#include <string.h>

#include "claw_lua_module.h"
#include "esp_log.h"

#define TRANSPOSE_ROWS 4
#define COORD_BITS 42
#define COORD_ONE (INT64_C(1) << COORD_BITS)
#define COORD_TO_Q16 (COORD_BITS - 16)

_Static_assert((int64_t)LUA_IMAGE_MAX_PIXELS * LUA_IMAGE_MAX_PIXELS <= COORD_ONE, "Insufficient sampling precision");
_Static_assert(LUA_IMAGE_MAX_PIXELS <= INT64_MAX / COORD_ONE, "Sampling coordinate too large");

static const char *TAG = "image_transform";

typedef struct {
    int length;
    int source_length;
    size_t stride;
    int64_t first;
    int64_t step;
} sample_axis_t;

typedef struct {
    sample_axis_t columns;
    sample_axis_t rows;
    lua_image_format_t src_format;
    lua_image_format_t dst_format;
    size_t dst_bpp;
    bool bilinear;
    bool copy_pixels;
    const lua_image_color_opts_t *opts;
} transform_plan_t;

static sample_axis_t make_axis(int source_length, size_t stride, int length, bool reverse, bool bilinear)
{
    int64_t span = source_length * COORD_ONE;
    int64_t step;
    if (bilinear) {
        /* Keep the Q16 interpolation grid shared with the RGB565 kernel. */
        step = span / length;
        if (length <= UINT16_MAX + 1) {
            step = (step >> COORD_TO_Q16) << COORD_TO_Q16;
        }
    } else {
        /* Rounding up keeps exact boundaries. Drift stays below 1/length,
         * so every index is floor(x * source_length / length). */
        step = (span + length - 1) / length;
    }
    return (sample_axis_t) {
        .length = length,
        .source_length = source_length,
        .stride = stride,
        .first = reverse ? (length - 1) * step : 0,
        .step = reverse ? -step : step,
    };
}

static inline void copy_pixel(uint8_t *dst, const uint8_t *src, size_t bpp)
{
    /* Constant sizes also allow unaligned RGB565 and RGBA loads. */
    switch (bpp) {
    case 1:
        *dst = *src;
        break;
    case 2:
        memcpy(dst, src, 2);
        break;
    case 3:
        memcpy(dst, src, 3);
        break;
    default:
        memcpy(dst, src, 4);
        break;
    }
}

/* Quarter turns read consecutive input pixels together instead of revisiting
 * the same PSRAM cache line after walking an entire source column. */
static void transpose_rgb565_span(uint16_t *dst, const uint16_t *row, const transform_plan_t *plan, int x, int count)
{
    const int width = plan->columns.length;
    const int dx = plan->columns.step < 0 ? -1 : 1;
    const int dy = plan->rows.step < 0 ? -1 : 1;
    const size_t stride = plan->columns.stride / sizeof(*row);
    int ix = dx < 0 ? width - 1 - x : x;
    for (int i = 0; i < count; i++, ix += dx) {
        const uint16_t *p = row + (size_t)ix * stride;
        dst[i] = p[0];
        dst[i + width] = p[dy];
        dst[i + 2 * width] = p[2 * dy];
        dst[i + 3 * width] = p[3 * dy];
    }
}

static void copy_rgb565_span(uint16_t *dst, const uint16_t *row, int count, size_t stride, int64_t sx, int64_t step)
{
    if ((step & (COORD_ONE - 1)) == 0) {
        /* The offset, not a pointer, may wrap after the last reversed sample. */
        size_t offset = (size_t)(sx >> COORD_BITS) * stride;
        size_t delta = (size_t)(step >> COORD_BITS) * stride;
        for (int i = 0; i < count; i++, offset += delta) {
            dst[i] = row[offset];
        }
    } else {
        for (int i = 0; i < count; i++, sx += step) {
            dst[i] = row[(size_t)(sx >> COORD_BITS) * stride];
        }
    }
}

static esp_err_t render_pixels(lua_State *L, const transform_plan_t *plan, const uint8_t *crop, uint8_t *dst)
{
    const sample_axis_t *cols = &plan->columns;
    const sample_axis_t *rows = &plan->rows;
    bool copy_rows = plan->copy_pixels && cols->step == COORD_ONE && cols->stride == plan->dst_bpp;
    /* Keep wide coordinates, unaligned loads and color conversion on the generic path. */
    bool native565 = plan->src_format == LUA_IMAGE_FORMAT_RGB565LE && plan->dst_format == plan->src_format &&
                     !plan->opts->dither && ((uintptr_t)crop & 1) == 0 &&
                     cols->source_length <= UINT16_MAX && cols->length <= UINT16_MAX + 1;
    bool transpose = native565 && plan->copy_pixels && rows->stride == sizeof(uint16_t) &&
                     rows->length == rows->source_length && cols->length == cols->source_length;
    int budget = 0;
    int64_t sy = rows->first;

    for (int y = 0; y < rows->length;) {
        int lines = transpose && rows->length - y >= TRANSPOSE_ROWS ? TRANSPOSE_ROWS : 1;
        int iy = (int)(sy >> COORD_BITS);
        const uint8_t *row = crop + (size_t)iy * rows->stride;
        size_t dy = iy + 1 < rows->source_length ? rows->stride : 0;
        uint16_t fy = (uint16_t)(sy >> COORD_TO_Q16);
        int64_t sx = cols->first;

        /* Bound cancellation latency even for a single very wide row. */
        for (int x = 0; x < cols->length;) {
            if (budget < lines) {
                if (lua_image_processing_stopped(L)) {
                    return ESP_ERR_NOT_FINISHED;
                }
                budget = LUA_IMAGE_POLL_PIXELS;
            }
            int limit = budget / lines;
            int count = cols->length - x < limit ? cols->length - x : limit;
            budget -= count * lines;
            if (lines == TRANSPOSE_ROWS) {
                transpose_rgb565_span((uint16_t *)dst, (const uint16_t *)row, plan, x, count);
                dst += (size_t)count * sizeof(uint16_t);
                x += count;
                continue;
            }
            if (copy_rows) {
                size_t bytes = (size_t)count * plan->dst_bpp;
                memcpy(dst, row + (size_t)x * plan->dst_bpp, bytes);
                dst += bytes;
                x += count;
                continue;
            }

            if (native565) {
                uint16_t *out = (uint16_t *)dst;
                const uint16_t *in = (const uint16_t *)row;
                size_t stride = cols->stride / sizeof(*in);
                /* Integer sampling positions have exactly one nonzero bilinear weight. */
                if (plan->copy_pixels || (fy == 0 && ((sx | cols->step) & (COORD_ONE - 1)) == 0)) {
                    copy_rgb565_span(out, in, count, stride, sx, cols->step);
                } else {
                    uint32_t pos = (uint32_t)(sx >> COORD_TO_Q16);
                    uint32_t step = (uint32_t)(cols->step >> COORD_TO_Q16);
                    lua_image_resize_rgb565_span(out, in, count, cols->source_length, stride, dy / sizeof(*in), pos, step, fy);
                }
                dst += (size_t)count * sizeof(*out);
                sx += count * cols->step;
                x += count;
                continue;
            }
            int end = x + count;
            for (; x < end; x++, sx += cols->step, dst += plan->dst_bpp) {
                int ix = (int)(sx >> COORD_BITS);
                const uint8_t *pixel = row + (size_t)ix * cols->stride;
                if (plan->copy_pixels) {
                    copy_pixel(dst, pixel, plan->dst_bpp);
                    continue;
                }
                uint8_t rgba[4];
                if (plan->bilinear) {
                    size_t dx = ix + 1 < cols->source_length ? cols->stride : 0;
                    lua_image_bilinear_sample(pixel, dx, dy, (uint16_t)(sx >> COORD_TO_Q16), fy, plan->src_format, rgba);
                } else {
                    lua_image_unpack_pixel(pixel, plan->src_format, rgba);
                }
                if (plan->src_format == LUA_IMAGE_FORMAT_GRAY8 && plan->dst_format == LUA_IMAGE_FORMAT_GRAY8) {
                    *dst = rgba[0];
                } else {
                    lua_image_pack_pixel(dst, plan->dst_format, rgba, x, y, plan->opts);
                }
            }
        }
        dst += (size_t)(lines - 1) * cols->length * plan->dst_bpp;
        sy += lines * rows->step;
        y += lines;
    }
    return ESP_OK;
}

esp_err_t lua_image_transform_pixels(lua_State *L, const lua_image_source_t *src, const lua_image_rect_t *rect,
                                     int dst_width, int dst_height, int angle, bool flip_x, bool flip_y,
                                     lua_image_resize_filter_t filter, lua_image_format_t format,
                                     const lua_image_color_opts_t *opts, lua_image_view_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (L == NULL || src == NULL || src->data == NULL || rect == NULL || opts == NULL ||
            (src->format == LUA_IMAGE_FORMAT_RGBA8888 && format != LUA_IMAGE_FORMAT_RGBA8888 && !opts->has_background) ||
            (angle != 0 && angle != 90 && angle != 180 && angle != 270) ||
            (filter != LUA_IMAGE_RESIZE_FILTER_NEAREST && filter != LUA_IMAGE_RESIZE_FILTER_BILINEAR)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!lua_image_format_is_pixel(src->format) || !lua_image_format_is_pixel(format)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    size_t src_bpp = lua_image_format_bytes_per_pixel(src->format);
    size_t dst_bpp = lua_image_format_bytes_per_pixel(format);
    if (src->width <= 0 || src->height <= 0 || dst_width <= 0 || dst_height <= 0 ||
            rect->x < 0 || rect->y < 0 || rect->width <= 0 || rect->height <= 0 ||
            rect->x > src->width - rect->width || rect->y > src->height - rect->height ||
            (size_t)src->width > LUA_IMAGE_MAX_PIXELS / (size_t)src->height ||
            (size_t)src->width > src->bytes / (size_t)src->height / src_bpp ||
            (size_t)dst_width > LUA_IMAGE_MAX_PIXELS / (size_t)dst_height ||
            (size_t)dst_width > SIZE_MAX / (size_t)dst_height / dst_bpp) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (claw_lua_runtime_stop_requested(L)) {
        return ESP_ERR_NOT_FINISHED;
    }

    /* Transpose the crop strides for quarter turns, then reverse axes in output space. */
    bool swap = angle == 90 || angle == 270;
    bool reverse_x = flip_x != (angle == 90 || angle == 180);
    bool reverse_y = flip_y != (angle == 180 || angle == 270);
    bool scaled = dst_width != rect->width || dst_height != rect->height;
    bool bilinear = scaled && filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR;
    size_t stride = (size_t)src->width * src_bpp;
    const uint8_t *crop = src->data + (size_t)rect->y * stride + (size_t)rect->x * src_bpp;
    const transform_plan_t plan = {
        .columns = swap ? make_axis(rect->height, stride, dst_height, reverse_x, bilinear) :
        make_axis(rect->width, src_bpp, dst_width, reverse_x, bilinear),
        .rows = swap ? make_axis(rect->width, src_bpp, dst_width, reverse_y, bilinear) :
        make_axis(rect->height, stride, dst_height, reverse_y, bilinear),
        .src_format = src->format,
        .dst_format = format,
        .dst_bpp = dst_bpp,
        .bilinear = bilinear,
        .copy_pixels = src->format == format && !bilinear && (!scaled || !opts->dither),
        .opts = opts,
    };

    size_t bytes = (size_t)dst_width * (size_t)dst_height * dst_bpp;
    uint8_t *buffer = lua_image_alloc_pixels(L, bytes);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "transform output alloc failed: %u bytes", (unsigned)bytes);
        return ESP_ERR_NO_MEM;
    }
    out->data = buffer;
    out->owned = true;
    esp_err_t err = render_pixels(L, &plan, crop, buffer);
    if (err != ESP_OK) {
        lua_image_release_view(out);
        return err;
    }
    out->bytes = bytes;
    out->width = plan.columns.length;
    out->height = plan.rows.length;
    out->format = format;
    memcpy(out->source_format, src->source_format, sizeof(out->source_format) - 1);
    return ESP_OK;
}
