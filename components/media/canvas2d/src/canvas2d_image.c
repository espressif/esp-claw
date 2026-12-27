/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_image.h"

#include <string.h>
#include "canvas2d_priv.h"

/* Determinants below this magnitude map the source region to less than a pixel's width. */
#define AFFINE_MIN_DET 1e-6f
/* Accelerated copies keep scaled block sizes well inside int. */
#define ACCEL_MAX_SCALE 64.0f
#define LANES 0x00FF00FFU

static int64_t max64(int64_t a, int64_t b)
{
    return a > b ? a : b;
}

static int64_t min64(int64_t a, int64_t b)
{
    return a < b ? a : b;
}

static c2d_premul_t fade(c2d_premul_t c, uint32_t opacity)
{
    if (opacity < 255) {
        c.r = (uint8_t)c2d_mul255(c.r, opacity);
        c.g = (uint8_t)c2d_mul255(c.g, opacity);
        c.b = (uint8_t)c2d_mul255(c.b, opacity);
        c.a = (uint8_t)c2d_mul255(c.a, opacity);
    }
    return c;
}

esp_err_t c2d_image_layout(const canvas2d_image_t *image, int *bpp, size_t *stride)
{
    if (!image || !image->pixels || image->width <= 0 || image->height <= 0 ||
            image->format < CANVAS2D_IMAGE_RGB565 || image->format > CANVAS2D_IMAGE_RGBA8888) {
        return ESP_ERR_INVALID_ARG;
    }
    *bpp = image->format == CANVAS2D_IMAGE_RGB565 ? 2 : image->format >= CANVAS2D_IMAGE_ARGB8888 ? 4 : 3;
    if ((size_t)image->width > SIZE_MAX / (size_t)(*bpp)) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t row_bytes = (size_t)image->width * (size_t)(*bpp);
    *stride = image->stride ? image->stride : row_bytes;
    if (*stride < row_bytes || (size_t)(image->height - 1) > (SIZE_MAX - row_bytes) / *stride ||
            image->length < (size_t)(image->height - 1) * *stride + row_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

static inline __attribute__((always_inline)) void composite_argb(uint8_t *dst, canvas2d_format_t format, int bpp,
                                                                 const uint8_t *src, int count)
{
    for (int i = 0; i < count; ++i, dst += bpp, src += 4) {
        uint32_t a = src[3];
        if (a == 255) {
            if (format == CANVAS2D_FORMAT_RGB565) {
                *(uint16_t *)dst = c2d_pack565(src[2], src[1], src[0]);
            } else {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
                if (format == CANVAS2D_FORMAT_ARGB8888) {
                    dst[3] = 255;
                }
            }
        } else if (a) {
            c2d_put_premul(dst, format, (c2d_premul_t) {
                src[2], src[1], src[0], (uint8_t)a
            });
        }
    }
}

/* Source-over of one row of premultiplied ARGB8888 pixels, the hot path for cached layers. */
static void composite_argb_row(canvas2d_handle_t handle, uint8_t *dst, const uint8_t *src, int count)
{
    if (handle->format == CANVAS2D_FORMAT_RGB565 && (((uintptr_t)src | (uintptr_t)dst) & 1U) == 0 && ((uintptr_t)src & 3U) == 0) {
        const uint32_t *s = (const uint32_t *)(const void *)src;
        uint16_t *d = (uint16_t *)(void *)dst;
        for (int i = 0; i < count; ++i) {
            if (s[i] >> 24) {
                d[i] = c2d_over565(d[i], s[i]);
            }
        }
    } else if (handle->format == CANVAS2D_FORMAT_RGB565) {
        composite_argb(dst, CANVAS2D_FORMAT_RGB565, 2, src, count);
    } else {
        composite_argb(dst, handle->format, handle->bpp, src, count);
    }
}

/* c2d_mul255 on two byte lanes at once; products stay below 65536, so lanes never carry into each other. */
static inline uint32_t mul255_lanes(uint32_t lanes, uint32_t f)
{
    uint32_t v = lanes * f + 0x00800080U;
    return ((v + ((v >> 8) & LANES)) >> 8) & LANES;
}

static inline __attribute__((always_inline)) void put_argb(uint8_t *dst, canvas2d_format_t format, uint32_t p,
                                                           uint32_t opacity)
{
    if (opacity < 255) {
        p = mul255_lanes(p & LANES, opacity) | (mul255_lanes((p >> 8) & LANES, opacity) << 8);
    }
    uint32_t a = p >> 24;
    if (!a) {
        return;
    }
    if (format == CANVAS2D_FORMAT_RGB565) {
        *(uint16_t *)dst = c2d_over565(*(uint16_t *)dst, p);
    } else {
        c2d_put_premul(dst, format, (c2d_premul_t) {
            (uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p, (uint8_t)a
        });
    }
}

/* Nearest source column of consecutive target pixels, stepped exactly as offset * sw / dw without division. */
typedef struct {
    int x, error, step, remainder, dw;
} column_t;

static inline __attribute__((always_inline)) int column_next(column_t *c)
{
    int x = c->x;
    c->x += c->step;
    c->error += c->remainder;
    if (c->error >= c->dw) {
        c->x++;
        c->error -= c->dw;
    }
    return x;
}

/* One nearest-sampled row; RGB565 targets with RGB565 or word-aligned ARGB8888 sources skip the generic conversions. */
static void scaled_row(canvas2d_handle_t handle, uint8_t *dst, const uint8_t *src, canvas2d_image_format_t format,
                       int bpp, column_t col, int count, uint32_t opacity)
{
    bool rgb565 = handle->format == CANVAS2D_FORMAT_RGB565 && ((uintptr_t)dst & 1U) == 0;
    if (rgb565 && format == CANVAS2D_IMAGE_RGB565 && ((uintptr_t)src & 1U) == 0) {
        const uint16_t *s = (const uint16_t *)(const void *)src;
        uint16_t *d = (uint16_t *)(void *)dst;
        if (opacity == 255) {
            for (int i = 0; i < count; ++i) {
                d[i] = s[column_next(&col)];
            }
            return;
        }
        for (int i = 0; i < count; ++i) {
            uint32_t v = s[column_next(&col)], r = v >> 11, g = (v >> 5) & 63U, b = v & 31U;
            uint32_t p = 0xFF000000U | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
            put_argb((uint8_t *)(d + i), CANVAS2D_FORMAT_RGB565, p, opacity);
        }
        return;
    }
    if (rgb565 && format == CANVAS2D_IMAGE_ARGB8888 && ((uintptr_t)src & 3U) == 0) {
        /* Little-endian B, G, R, A bytes already form premultiplied 0xAARRGGBB. */
        const uint32_t *s = (const uint32_t *)(const void *)src;
        for (int i = 0; i < count; ++i, dst += 2) {
            put_argb(dst, CANVAS2D_FORMAT_RGB565, s[column_next(&col)], opacity);
        }
        return;
    }
    for (int i = 0; i < count; ++i, dst += handle->bpp) {
        c2d_put_premul(dst, handle->format, fade(c2d_read_pixel(src + (size_t)column_next(&col) * bpp, format), opacity));
    }
}

/* Resolve a source region whose zero sizes extend to the image edge. */
static esp_err_t source_region(const canvas2d_image_t *image, int x, int y, int w, int h, int region[4])
{
    if (x < 0 || y < 0 || x >= image->width || y >= image->height || w < 0 || h < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    region[0] = x;
    region[1] = y;
    region[2] = w ? w : image->width - x;
    region[3] = h ? h : image->height - y;
    return region[2] > image->width - x || region[3] > image->height - y ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

/* Device-space placement of a source region snapped to whole pixels. */
typedef struct {
    const canvas2d_image_t *image;
    int bpp;
    size_t stride;
    int sx, sy, sw, sh;       /* source region */
    int64_t dx, dy;           /* device top-left corner */
    int dw, dh;               /* device size, positive */
    uint8_t opacity;
} snapped_draw_t;

/* Copy or nearest-scale a source region into a pixel-aligned device box, clipped. */
static void draw_snapped(canvas2d_handle_t handle, const snapped_draw_t *d)
{
    const c2d_state_t *s = &handle->state;
    const canvas2d_image_t *image = d->image;
    const int bpp = d->bpp, sx = d->sx, sy = d->sy, sw = d->sw, sh = d->sh, dw = d->dw, dh = d->dh;
    const int64_t dx = d->dx, dy = d->dy;
    const size_t stride = d->stride;
    int64_t left = max64(dx, s->clip_x0), top = max64(dy, s->clip_y0);
    int64_t right = min64(dx + dw, s->clip_x1), bottom = min64(dy + dh, s->clip_y1);
    if (left >= right || top >= bottom || d->opacity == 0) {
        return;
    }
    bool unscaled = sw == dw && sh == dh;
    bool opaque_copy = d->opacity == 255 &&
                       ((handle->format == CANVAS2D_FORMAT_RGB565 && image->format == CANVAS2D_IMAGE_RGB565) ||
                        (handle->format == CANVAS2D_FORMAT_BGR888 && image->format == CANVAS2D_IMAGE_BGR888));
    int width = (int)(right - left);
    if (opaque_copy && unscaled) {
        /* Unscaled strips need no per-row coordinate division. */
        size_t bytes = (size_t)width * bpp;
        const uint8_t *src = image->pixels + (size_t)(sy + top - dy) * stride + (size_t)(sx + left - dx) * bpp;
        uint8_t *dst = handle->pixels + (size_t)top * handle->stride + (size_t)left * handle->bpp;
        for (int row = 0; row < bottom - top; row++) {
            memcpy(dst + (size_t)row * handle->stride, src + (size_t)row * stride, bytes);
        }
    } else if (unscaled && d->opacity == 255 && image->format == CANVAS2D_IMAGE_ARGB8888) {
        const uint8_t *src = image->pixels + (size_t)(sy + top - dy) * stride + (size_t)(sx + left - dx) * bpp;
        for (int64_t yy = top; yy < bottom; yy++, src += stride) {
            composite_argb_row(handle, handle->pixels + (size_t)yy * handle->stride + (size_t)left * handle->bpp, src, width);
        }
    } else {
        const column_t first = {
            .x = sx + (int)((left - dx) * sw / dw), .error = (int)((left - dx) * sw % dw),
            .step = sw / dw, .remainder = sw % dw, .dw = dw,
        };
        /* Opaque copies of the previous source row repeat the previous target row. */
        int previous_y = -1;
        for (int64_t yy = top; yy < bottom; yy++) {
            int source_y = sy + (int)((yy - dy) * sh / dh);
            uint8_t *dst = handle->pixels + (size_t)yy * handle->stride + (size_t)left * handle->bpp;
            if (opaque_copy && source_y == previous_y) {
                memcpy(dst, dst - handle->stride, (size_t)width * handle->bpp);
                continue;
            }
            previous_y = source_y;
            scaled_row(handle, dst, image->pixels + (size_t)source_y * stride, image->format, bpp, first, width, d->opacity);
        }
    }
    c2d_mark(handle, (float)left, (float)top, (float)right, (float)bottom);
}

esp_err_t canvas2d_draw_image(canvas2d_handle_t handle, float x, float y, const canvas2d_image_t *image,
                              const canvas2d_image_options_t *options)
{
    int bpp;
    size_t stride;
    if (!handle || !isfinite(x) || !isfinite(y)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = c2d_image_layout(image, &bpp, &stride);
    if (err != ESP_OK) {
        return err;
    }
    const canvas2d_image_options_t defaults = {.opacity = 255};
    const canvas2d_image_options_t *o = options ? options : &defaults;
    if (!(o->width >= 0 && o->width <= C2D_COORD_MAX) || !(o->height >= 0 && o->height <= C2D_COORD_MAX)) {
        return ESP_ERR_INVALID_ARG;
    }
    int region[4];
    err = source_region(image, o->source_x, o->source_y, o->source_width, o->source_height, region);
    if (err != ESP_OK) {
        return err;
    }
    float dw = o->width ? o->width : (float)region[2], dh = o->height ? o->height : (float)region[3];
    const c2d_state_t *s = &handle->state;
    if (c2d_axis_aligned(s) && s->m.a > 0 && s->m.d > 0) {
        /* Snap the edges in device space so fractional sizes survive scaling. */
        float fx0 = c2d_map_x(s, x, y), fy0 = c2d_map_y(s, x, y);
        float fx1 = fx0 + dw * s->m.a, fy1 = fy0 + dh * s->m.d;
        if (!c2d_in_range(fx0) || !c2d_in_range(fy0) || !c2d_in_range(fx1) || !c2d_in_range(fy1)) {
            return ESP_OK;
        }
        snapped_draw_t snapped = {
            .image = image, .bpp = bpp, .stride = stride,
            .sx = region[0], .sy = region[1], .sw = region[2], .sh = region[3],
            .dx = c2d_floor(fx0 + 0.5f), .dy = c2d_floor(fy0 + 0.5f), .opacity = o->opacity,
        };
        snapped.dw = (int)(c2d_floor(fx1 + 0.5f) - snapped.dx);
        snapped.dh = (int)(c2d_floor(fy1 + 0.5f) - snapped.dy);
        if (snapped.dw <= 0 || snapped.dh <= 0) {
            return ESP_OK;
        }
        /* Unscaled copies look the same either way; only resized images are smoothed. */
        if (!o->smooth || (snapped.dw == region[2] && snapped.dh == region[3])) {
            draw_snapped(handle, &snapped);
            return ESP_OK;
        }
    }
    const canvas2d_transform_options_t transformed = {
        .transform = {.a = dw / (float)region[2], .d = dh / (float)region[3], .e = x, .f = y},
        .source_x = region[0], .source_y = region[1], .source_width = region[2], .source_height = region[3],
        .opacity = o->opacity, .smooth = o->smooth,
    };
    return canvas2d_draw_image_transformed(handle, image, &transformed);
}

/* Narrow [*k0, *k1) to the steps k where lo < u0 + du * k < hi, padded by one step for rounding. */
static void axis_span(float u0, float du, float lo, float hi, int *k0, int *k1)
{
    if (du > -1e-9f && du < 1e-9f) {
        if (!(u0 > lo - 1.0f && u0 < hi + 1.0f)) {
            *k1 = *k0;
        }
        return;
    }
    float t0 = (lo - u0) / du, t1 = (hi - u0) / du;
    if (t0 > t1) {
        float t = t0;
        t0 = t1;
        t1 = t;
    }
    /* Clamp before converting so far-away regions cannot overflow int. */
    t0 = c2d_maxf(t0, (float)(*k0) - 1.0f);
    t1 = c2d_minf(t1, (float)(*k1) + 1.0f);
    int a = c2d_floor(t0) - 1, b = c2d_ceil(t1) + 1;
    *k0 = a > *k0 ? a : *k0;
    *k1 = b < *k1 ? b : *k1;
}

typedef struct {
    const uint8_t *pixels;
    size_t stride;
    int bpp, width, height;
    canvas2d_image_format_t format;
    bool words; /* ARGB8888 pixels and stride are 4-byte aligned, so a texel is one 32-bit load */
} sampler_t;

static inline __attribute__((always_inline)) c2d_premul_t texel(const sampler_t *s, canvas2d_image_format_t format,
                                                                int x, int y)
{
    return c2d_read_pixel(s->pixels + (size_t)y * s->stride + (size_t)x * s->bpp, format);
}

static inline __attribute__((always_inline)) c2d_premul_t tap(const sampler_t *s, canvas2d_image_format_t format,
                                                              int x, int y)
{
    if ((unsigned)x >= (unsigned)s->width || (unsigned)y >= (unsigned)s->height) {
        return (c2d_premul_t) {
            0
        };
    }
    return texel(s, format, x, y);
}

/* Bilinear filtering with transparent texels outside the region, so edges fade over one pixel. */
static inline __attribute__((always_inline)) c2d_premul_t bilinear(const sampler_t *s, canvas2d_image_format_t format,
                                                                   float u, float v)
{
    u -= 0.5f;
    v -= 0.5f;
    int x = c2d_floor(u), y = c2d_floor(v);
    uint32_t fu = (uint32_t)((u - (float)x) * 256.0f), fv = (uint32_t)((v - (float)y) * 256.0f);
    fu = fu > 256U ? 256U : fu;
    fv = fv > 256U ? 256U : fv;
    c2d_premul_t t[4];
    if ((unsigned)x < (unsigned)(s->width - 1) && (unsigned)y < (unsigned)(s->height - 1)) {
        t[0] = texel(s, format, x, y);
        t[1] = texel(s, format, x + 1, y);
        t[2] = texel(s, format, x, y + 1);
        t[3] = texel(s, format, x + 1, y + 1);
    } else {
        t[0] = tap(s, format, x, y);
        t[1] = tap(s, format, x + 1, y);
        t[2] = tap(s, format, x, y + 1);
        t[3] = tap(s, format, x + 1, y + 1);
    }
    uint32_t w[4] = {(256U - fu) * (256U - fv), fu * (256U - fv), (256U - fu) * fv, fu * fv};
    uint32_t r = 32768U, g = 32768U, b = 32768U, a = 32768U;
    for (int i = 0; i < 4; ++i) {
        r += w[i] * t[i].r;
        g += w[i] * t[i].g;
        b += w[i] * t[i].b;
        a += w[i] * t[i].a;
    }
    return (c2d_premul_t) {
        .r = (uint8_t)(r >> 16), .g = (uint8_t)(g >> 16), .b = (uint8_t)(b >> 16), .a = (uint8_t)(a >> 16)
    };
}

typedef struct {
    float u, v, du, dv;
    uint32_t opacity;
    bool smooth;
} sample_row_t;

static inline __attribute__((always_inline)) void transform_row(canvas2d_handle_t handle, const sampler_t *s,
                                                                canvas2d_image_format_t format, const sample_row_t *row,
                                                                uint8_t *dst, int count)
{
    float u = row->u, v = row->v;
    for (int k = 0; k < count; ++k, u += row->du, v += row->dv, dst += handle->bpp) {
        c2d_premul_t c = row->smooth ? bilinear(s, format, u, v) : tap(s, format, c2d_floor(u), c2d_floor(v));
        c2d_put_premul(dst, handle->format, fade(c, row->opacity));
    }
}

/* Float sampling for steps or sources too large for the fixed-point loops. */
static C2D_HOT_O2 void sample_row(canvas2d_handle_t handle, const sampler_t *s, const sample_row_t *row, uint8_t *dst, int count)
{
    transform_row(handle, s, s->format, row, dst, count);
}

/* Fixed-point sampling: 16 fraction bits, limited so coordinates and steps stay far from int32 overflow. */
#define FIXED_ONE 65536
#define FIXED_STEP_LIMIT 1024.0f
#define FIXED_SOURCE_LIMIT 16384

typedef struct {
    int32_t u, v, du, dv;
    uint32_t opacity;
} fixed_row_t;

/* One texel as packed premultiplied 0xAARRGGBB; constant formats inline to a single conversion. */
static inline __attribute__((always_inline)) uint32_t packed_texel(const sampler_t *s, canvas2d_image_format_t format,
                                                                   bool words, int x, int y)
{
    if (words) {
        /* Little-endian B, G, R, A bytes already form 0xAARRGGBB. */
        return ((const uint32_t *)(const void *)(s->pixels + (size_t)y * s->stride))[x];
    }
    c2d_premul_t c = texel(s, format, x, y);
    return (uint32_t)c.b | ((uint32_t)c.g << 8) | ((uint32_t)c.r << 16) | ((uint32_t)c.a << 24);
}

static inline __attribute__((always_inline)) uint32_t packed_tap(const sampler_t *s, canvas2d_image_format_t format,
                                                                 bool words, int x, int y)
{
    return (unsigned)x < (unsigned)s->width && (unsigned)y < (unsigned)s->height ? packed_texel(s, format, words, x, y) : 0;
}

/* Interpolate two pixels' red/blue or alpha/green byte pairs at once; f is in [0, 256]. */
static inline uint32_t lerp_lanes(uint32_t a, uint32_t b, uint32_t f)
{
    return ((a * (256U - f) + b * f) >> 8) & LANES;
}

static inline __attribute__((always_inline)) uint32_t packed_bilinear(const sampler_t *s,
                                                                      canvas2d_image_format_t format, bool words,
                                                                      int32_t u, int32_t v)
{
    u -= FIXED_ONE / 2;
    v -= FIXED_ONE / 2;
    int x = u >> 16, y = v >> 16;
    uint32_t fu = ((uint32_t)u >> 8) & 255U, fv = ((uint32_t)v >> 8) & 255U, p[4];
    if ((unsigned)x < (unsigned)(s->width - 1) && (unsigned)y < (unsigned)(s->height - 1)) {
        p[0] = packed_texel(s, format, words, x, y);
        p[1] = packed_texel(s, format, words, x + 1, y);
        p[2] = packed_texel(s, format, words, x, y + 1);
        p[3] = packed_texel(s, format, words, x + 1, y + 1);
    } else {
        p[0] = packed_tap(s, format, words, x, y);
        p[1] = packed_tap(s, format, words, x + 1, y);
        p[2] = packed_tap(s, format, words, x, y + 1);
        p[3] = packed_tap(s, format, words, x + 1, y + 1);
    }
    if ((p[0] | p[1] | p[2] | p[3]) == 0) {
        return 0;
    }
    uint32_t rb = lerp_lanes(lerp_lanes(p[0] & LANES, p[1] & LANES, fu), lerp_lanes(p[2] & LANES, p[3] & LANES, fu), fv);
    uint32_t ag = lerp_lanes(lerp_lanes((p[0] >> 8) & LANES, (p[1] >> 8) & LANES, fu),
                             lerp_lanes((p[2] >> 8) & LANES, (p[3] >> 8) & LANES, fu), fv);
    return rb | (ag << 8);
}

static inline __attribute__((always_inline)) void packed_row(const sampler_t *s, canvas2d_image_format_t source,
                                                             bool words, const fixed_row_t *row, uint8_t *dst, int count,
                                                             canvas2d_format_t format, int bpp, bool smooth)
{
    int32_t u = row->u, v = row->v;
    for (int k = 0; k < count; ++k, u += row->du, v += row->dv, dst += bpp) {
        uint32_t p = smooth ? packed_bilinear(s, source, words, u, v) : packed_tap(s, source, words, u >> 16, v >> 16);
        put_argb(dst, format, p, row->opacity);
    }
}

/* Nearest copy of an opaque source in the target's own format. */
static inline __attribute__((always_inline)) void copy_row(const sampler_t *s, const fixed_row_t *row, uint8_t *dst,
                                                           int count, int bpp)
{
    int32_t u = row->u, v = row->v;
    if (row->dv == 0) {
        int y = v >> 16;
        if ((unsigned)y >= (unsigned)s->height) {
            return;
        }
        const uint8_t *line = s->pixels + (size_t)y * s->stride;
        for (int k = 0; k < count; ++k, u += row->du, dst += bpp) {
            int x = u >> 16;
            if ((unsigned)x < (unsigned)s->width) {
                if (bpp == 2) {
                    *(uint16_t *)dst = *(const uint16_t *)(line + (size_t)x * 2);
                } else {
                    memcpy(dst, line + (size_t)x * 3, 3);
                }
            }
        }
        return;
    }
    for (int k = 0; k < count; ++k, u += row->du, v += row->dv, dst += bpp) {
        int x = u >> 16, y = v >> 16;
        if ((unsigned)x < (unsigned)s->width && (unsigned)y < (unsigned)s->height) {
            const uint8_t *p = s->pixels + (size_t)y * s->stride + (size_t)x * bpp;
            if (bpp == 2) {
                *(uint16_t *)dst = *(const uint16_t *)p;
            } else {
                memcpy(dst, p, 3);
            }
        }
    }
}

/* SWAR 5-bit RGB565 bilinear helpers: G sits in bits 21..26, R in 11..15, B in 0..4 with zero inter-lane carry. */
#define RGB565_SWAR_MASK 0x07E0F81FU
#define RGB565_SWAR_BIAS 0x02008010U

static inline __attribute__((always_inline)) uint32_t expand565(uint32_t px)
{
    return (px | (px << 16)) & RGB565_SWAR_MASK;
}

static inline __attribute__((always_inline)) uint32_t lerp565_swar(uint32_t a, uint32_t b, uint32_t w, uint32_t inv_w)
{
    return ((a * inv_w + b * w + RGB565_SWAR_BIAS) >> 5) & RGB565_SWAR_MASK;
}

/*
 * Fast axis-aligned opaque RGB565->RGB565 bilinear row. Interior pixels stay in RGB565 SWAR and reuse vertical
 * blends across consecutive target pixels; outer 1-pixel border falls back to packed_bilinear for exact edge fade.
 */
static C2D_HOT_O2 void smooth_565_row(const sampler_t *s, const fixed_row_t *row, uint8_t *dst, int count)
{
    int32_t va = row->v - FIXED_ONE / 2;
    int sy = va >> 16;
    if ((unsigned)sy >= (unsigned)(s->height - 1)) {
        packed_row(s, CANVAS2D_IMAGE_RGB565, false, row, dst, count, CANVAS2D_FORMAT_RGB565, 2, true);
        return;
    }
    const uint16_t *row0 = (const uint16_t *)(const void *)(s->pixels + (size_t)sy * s->stride);
    const uint16_t *row1 = (const uint16_t *)(const void *)(s->pixels + (size_t)(sy + 1) * s->stride);
    uint16_t *d = (uint16_t *)(void *)dst;
    const uint32_t wy = (((uint32_t)va & 0xFFFFU) + 1024U) >> 11;
    const uint32_t inv_wy = 32U - wy;
    const unsigned max_sx = (unsigned)(s->width - 1);
    int32_t u = row->u, du = row->du;
    int prev_sx = -2;
    uint32_t c0 = 0, c1 = 0;

    for (int k = 0; k < count; ++k, u += du) {
        int32_t ua = u - FIXED_ONE / 2;
        int sx = ua >> 16;
        if ((unsigned)sx < max_sx) {
            if (sx != prev_sx) {
                if (sx == prev_sx + 1) {
                    c0 = c1;
                    c1 = lerp565_swar(expand565(row0[sx + 1]), expand565(row1[sx + 1]), wy, inv_wy);
                } else {
                    c0 = lerp565_swar(expand565(row0[sx]), expand565(row1[sx]), wy, inv_wy);
                    c1 = lerp565_swar(expand565(row0[sx + 1]), expand565(row1[sx + 1]), wy, inv_wy);
                }
                prev_sx = sx;
            }
            uint32_t wx = (((uint32_t)ua & 0xFFFFU) + 1024U) >> 11;
            uint32_t r = lerp565_swar(c0, c1, wx, 32U - wx);
            d[k] = (uint16_t)(r | (r >> 16));
        } else {
            uint32_t p = packed_bilinear(s, CANVAS2D_IMAGE_RGB565, false, u, row->v);
            put_argb((uint8_t *)(d + k), CANVAS2D_FORMAT_RGB565, p, 255);
        }
    }
}

/* RGB565 targets with ARGB8888 or RGB565 sources are the hot cases and get branch-free loops; others share one. */
static void fixed_row(canvas2d_handle_t handle, const sampler_t *s, const fixed_row_t *row, uint8_t *dst, int count,
                      bool smooth, bool copy)
{
    if (copy) {
        copy_row(s, row, dst, count, handle->bpp);
    } else if (handle->format != CANVAS2D_FORMAT_RGB565) {
        packed_row(s, s->format, false, row, dst, count, handle->format, handle->bpp, smooth);
    } else if (s->words) {
        if (smooth) {
            packed_row(s, CANVAS2D_IMAGE_ARGB8888, true, row, dst, count, CANVAS2D_FORMAT_RGB565, 2, true);
        } else {
            packed_row(s, CANVAS2D_IMAGE_ARGB8888, true, row, dst, count, CANVAS2D_FORMAT_RGB565, 2, false);
        }
    } else if (s->format == CANVAS2D_IMAGE_RGB565 && smooth) {
        if (row->opacity == 255 && row->dv == 0 && (((uintptr_t)s->pixels | s->stride | (uintptr_t)dst) & 1U) == 0) {
            smooth_565_row(s, row, dst, count);
        } else {
            packed_row(s, CANVAS2D_IMAGE_RGB565, false, row, dst, count, CANVAS2D_FORMAT_RGB565, 2, true);
        }
    } else {
        packed_row(s, s->format, false, row, dst, count, CANVAS2D_FORMAT_RGB565, 2, smooth);
    }
}

/* Hand a filtered, integer-scaled, pixel-aligned opaque copy that stays inside the clip to the accelerator, if any. */
static bool accel_copy(canvas2d_handle_t handle, const canvas2d_image_t *image, const int region[4],
                       const canvas2d_affine_t *m, float ox, float oy, size_t stride)
{
    if (!handle->accel_copy || m->b != 0 || m->c != 0 || m->a != m->d || !(m->a >= 1.0f && m->a <= ACCEL_MAX_SCALE) ||
            m->a != floorf(m->a) || ox != floorf(ox) || oy != floorf(oy) ||
            stride != (size_t)image->width * handle->bpp || handle->stride != (size_t)handle->width * handle->bpp) {
        return false;
    }
    const c2d_state_t *s = &handle->state;
    int scale = (int)m->a;
    int64_t x = (int64_t)ox, y = (int64_t)oy;
    if (x < s->clip_x0 || y < s->clip_y0 || x + (int64_t)region[2] * scale > s->clip_x1 ||
            y + (int64_t)region[3] * scale > s->clip_y1) {
        return false;
    }
    const canvas2d_accel_copy_t copy = {
        .src = image->pixels, .src_width = image->width, .src_height = image->height,
        .src_x = region[0], .src_y = region[1], .width = region[2], .height = region[3],
        .dst = handle->pixels, .dst_width = handle->width, .dst_height = handle->height,
        .dst_x = (int)x, .dst_y = (int)y, .scale = scale, .format = handle->format,
    };
    return handle->accel_copy(handle->accel_ctx, &copy) == ESP_OK;
}

esp_err_t canvas2d_draw_image_transformed(canvas2d_handle_t handle, const canvas2d_image_t *image,
                                          const canvas2d_transform_options_t *options)
{
    int bpp;
    size_t stride;
    if (!handle || !options) {
        return ESP_ERR_INVALID_ARG;
    }
    const canvas2d_affine_t *u = &options->transform;
    if (!isfinite(u->a) || !isfinite(u->b) || !isfinite(u->c) || !isfinite(u->d) || !isfinite(u->e) || !isfinite(u->f)) {
        return ESP_ERR_INVALID_ARG;
    }
    const c2d_state_t *s = &handle->state;
    const canvas2d_affine_t *t = &s->m;
    const canvas2d_affine_t device = {
        .a = t->a * u->a + t->c * u->b, .b = t->b * u->a + t->d * u->b,
        .c = t->a * u->c + t->c * u->d, .d = t->b * u->c + t->d * u->d,
        .e = c2d_map_x(s, u->e, u->f), .f = c2d_map_y(s, u->e, u->f),
    };
    const canvas2d_affine_t *m = &device;
    esp_err_t err = c2d_image_layout(image, &bpp, &stride);
    int region[4];
    if (err == ESP_OK) {
        err = source_region(image, options->source_x, options->source_y, options->source_width, options->source_height, region);
    }
    if (err != ESP_OK) {
        return err;
    }
    float det = m->a * m->d - m->b * m->c;
    if (options->opacity == 0 || !(det > AFFINE_MIN_DET || det < -AFFINE_MIN_DET)) {
        return ESP_OK;
    }
    float ox = m->e, oy = m->f;
    float sw = (float)region[2], sh = (float)region[3];
    float cx[4] = {0, sw, 0, sw}, cy[4] = {0, 0, sh, sh};
    float x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (int i = 0; i < 4; ++i) {
        float px = m->a * cx[i] + m->c * cy[i] + ox, py = m->b * cx[i] + m->d * cy[i] + oy;
        x0 = c2d_minf(x0, px);
        x1 = c2d_maxf(x1, px);
        y0 = c2d_minf(y0, py);
        y1 = c2d_maxf(y1, py);
    }
    if (!c2d_in_range(x0) || !c2d_in_range(x1) || !c2d_in_range(y0) || !c2d_in_range(y1)) {
        return ESP_OK;
    }
    /* Bilinear edges reach half a texel past the region. */
    float pad = options->smooth ? 1.0f : 0.0f;
    int left = c2d_clampi(c2d_floor(x0 - pad), s->clip_x0, s->clip_x1), right = c2d_clampi(c2d_ceil(x1 + pad), s->clip_x0, s->clip_x1);
    int top = c2d_clampi(c2d_floor(y0 - pad), s->clip_y0, s->clip_y1), bottom = c2d_clampi(c2d_ceil(y1 + pad), s->clip_y0, s->clip_y1);
    if (left >= right || top >= bottom) {
        return ESP_OK;
    }
    const sampler_t sampler = {
        .pixels = image->pixels + (size_t)region[1] * stride + (size_t)region[0] * bpp, .stride = stride, .bpp = bpp,
        .width = region[2], .height = region[3], .format = image->format,
        .words = image->format == CANVAS2D_IMAGE_ARGB8888 && ((((uintptr_t)image->pixels | stride) & 3U) == 0),
    };
    float ia = m->d / det, ib = -m->b / det, ic = -m->c / det, id = m->a / det;
    float lo_u = options->smooth ? -0.5f : 0.0f, hi_u = sw - lo_u, lo_v = lo_u, hi_v = sh - lo_v;
    bool small_steps = fabsf(ia) < FIXED_STEP_LIMIT && fabsf(ib) < FIXED_STEP_LIMIT &&
                       region[2] <= FIXED_SOURCE_LIMIT && region[3] <= FIXED_SOURCE_LIMIT;
    bool opaque_copy = options->opacity == 255 &&
                       ((handle->format == CANVAS2D_FORMAT_RGB565 && image->format == CANVAS2D_IMAGE_RGB565) ||
                        (handle->format == CANVAS2D_FORMAT_BGR888 && image->format == CANVAS2D_IMAGE_BGR888));
    if (opaque_copy && options->smooth && accel_copy(handle, image, region, m, ox, oy, stride)) {
        c2d_mark(handle, (float)left, (float)top, (float)right, (float)bottom);
        return ESP_OK;
    }
    bool copy = opaque_copy && !options->smooth;
    bool fixed = small_steps;
    /* Axis-aligned opaque copies repeat the previous row while the source row is unchanged. */
    bool repeat_rows = copy && m->b == 0 && m->c == 0;
    int previous_v = -1, previous_k0 = 0, previous_k1 = 0;
    for (int y = top; y < bottom; ++y) {
        float py = (float)y + 0.5f - oy, px = (float)left + 0.5f - ox;
        float u = ia * px + ic * py, v = ib * px + id * py;
        int k0 = 0, k1 = right - left;
        axis_span(u, ia, lo_u, hi_u, &k0, &k1);
        axis_span(v, ib, lo_v, hi_v, &k0, &k1);
        if (k0 >= k1) {
            previous_v = -1;
            continue;
        }
        u += ia * (float)k0;
        v += ib * (float)k0;
        uint8_t *dst = handle->pixels + (size_t)y * handle->stride + (size_t)(left + k0) * handle->bpp;
        if (!fixed) {
            const sample_row_t row = {
                .u = u, .v = v, .du = ia, .dv = ib, .opacity = options->opacity, .smooth = options->smooth,
            };
            sample_row(handle, &sampler, &row, dst, k1 - k0);
            continue;
        }
        const fixed_row_t row = {
            .u = (int32_t)c2d_floor(u * FIXED_ONE), .v = (int32_t)c2d_floor(v * FIXED_ONE),
            .du = (int32_t)(ia * FIXED_ONE), .dv = (int32_t)(ib * FIXED_ONE), .opacity = options->opacity,
        };
        if (repeat_rows) {
            /* Only a row whose samples all land inside the source is safe to repeat; copy_row skips the others. */
            int source_v = row.v >> 16;
            int64_t last_u = (int64_t)row.u + (int64_t)row.du * (k1 - k0 - 1);
            bool inside = (unsigned)source_v < (unsigned)sampler.height && (unsigned)(row.u >> 16) < (unsigned)sampler.width &&
                          last_u >= 0 && (last_u >> 16) < sampler.width;
            if (inside && source_v == previous_v && k0 == previous_k0 && k1 == previous_k1) {
                memcpy(dst, dst - handle->stride, (size_t)(k1 - k0) * handle->bpp);
                continue;
            }
            previous_v = inside ? source_v : -1;
            previous_k0 = k0;
            previous_k1 = k1;
        }
        fixed_row(handle, &sampler, &row, dst, k1 - k0, options->smooth, copy);
    }
    c2d_mark(handle, (float)left, (float)top, (float)right, (float)bottom);
    return ESP_OK;
}
