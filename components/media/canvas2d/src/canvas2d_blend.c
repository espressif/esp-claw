/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

#include <string.h>

#define EXPAND_MASK 0x07E0F81FU
/* Constant-alpha runs at least this long amortize building the exact per-channel blend tables. */
#define LUT_RUN_MIN 64

/* 4x4 Bayer thresholds in [0, 16) for ordered dithering of gradients on RGB565. */
static const uint8_t s_bayer4[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

static inline uint32_t mul255(uint32_t a, uint32_t b)
{
    uint32_t v = a * b + 128U;
    return (v + (v >> 8)) >> 8;
}

/* Exact x / 255 for x in [0, 65534]. */
static inline uint32_t div255(uint32_t x)
{
    return (x * 0x8081U) >> 23;
}

static inline uint16_t pack565(uint32_t r, uint32_t g, uint32_t b)
{
    return (uint16_t)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
}

static inline uint32_t expand565(uint16_t c)
{
    return (c | ((uint32_t)c << 16)) & EXPAND_MASK;
}

/* Single-multiply blend with a 5-bit weight in [0, 32]. */
static inline uint16_t blend565_fast(uint16_t dst, uint32_t src_expanded, uint32_t a5)
{
    uint32_t d = expand565(dst);
    d = ((((src_expanded - d) * a5) >> 5) + d) & EXPAND_MASK;
    return (uint16_t)(d | (d >> 16));
}

static inline uint16_t blend565_exact(uint16_t dst, canvas2d_color_t c, uint32_t a)
{
    uint32_t inv = 255U - a;
    uint32_t r = div255((c.r >> 3) * a + (dst >> 11) * inv + 127U);
    uint32_t g = div255((c.g >> 2) * a + ((dst >> 5) & 63U) * inv + 127U);
    uint32_t b = div255((c.b >> 3) * a + (dst & 31U) * inv + 127U);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline void blend888(uint8_t *dst, canvas2d_color_t c, uint32_t a)
{
    if (a >= 255) {
        dst[0] = c.b;
        dst[1] = c.g;
        dst[2] = c.r;
        return;
    }
    uint32_t inv = 255U - a;
    dst[0] = (uint8_t)div255(c.b * a + dst[0] * inv + 127U);
    dst[1] = (uint8_t)div255(c.g * a + dst[1] * inv + 127U);
    dst[2] = (uint8_t)div255(c.r * a + dst[2] * inv + 127U);
}

/* Source-over onto premultiplied BGRA. */
static inline void blend8888(uint8_t *dst, canvas2d_color_t c, uint32_t a)
{
    if (a >= 255) {
        dst[0] = c.b;
        dst[1] = c.g;
        dst[2] = c.r;
        dst[3] = 255;
        return;
    }
    uint32_t inv = 255U - a;
    dst[0] = (uint8_t)div255(c.b * a + dst[0] * inv + 127U);
    dst[1] = (uint8_t)div255(c.g * a + dst[1] * inv + 127U);
    dst[2] = (uint8_t)div255(c.r * a + dst[2] * inv + 127U);
    dst[3] = (uint8_t)div255(255U * a + dst[3] * inv + 127U);
}

static inline void put565(uint16_t *dst, uint16_t color, uint32_t expanded, uint32_t a)
{
    if (a >= 255) {
        *dst = color;
    } else if (a) {
        uint32_t a5 = (a + 4U) >> 3;
        if (a5) {
            *dst = blend565_fast(*dst, expanded, a5);
        }
    }
}

bool c2d_blitter_init(c2d_blitter_t *b, canvas2d_handle_t canvas, const canvas2d_paint_t *paint)
{
    *b = (c2d_blitter_t) {
        .canvas = canvas, .antialias = paint->antialias, .color = paint->color, .gradient = paint->gradient,
    };
    const c2d_state_t *s = &canvas->state;
    if (s->clip_x0 >= s->clip_x1 || s->clip_y0 >= s->clip_y1) {
        return false;
    }
    const canvas2d_gradient_t *g = paint->gradient;
    if (!g) {
        b->shader = C2D_SHADER_SOLID;
        b->rgb565 = pack565(paint->color.r, paint->color.g, paint->color.b);
        b->expanded565 = expand565(b->rgb565);
        return paint->color.a != 0;
    }
    /* Offsets are evaluated at device pixel centers relative to the gradient origin mapped to the device. */
    const canvas2d_affine_t *m = &s->m;
    bool uniform = c2d_uniform(s);
    if (uniform) {
        b->gx = 0.5f - m->e - g->x0 * m->a;
        b->gy = 0.5f - m->f - g->y0 * m->a;
    } else {
        b->gx = 0.5f - c2d_map_x(s, g->x0, g->y0);
        b->gy = 0.5f - c2d_map_y(s, g->x0, g->y0);
    }
    /* Inverse of the linear part maps device offsets back to user offsets. */
    float det = m->a * m->d - m->b * m->c;
    float ia = m->d / det, ib = -m->b / det, ic = -m->c / det, id = m->a / det;
    if (g->kind == CANVAS2D_GRADIENT_LINEAR) {
        float dx = g->x1 - g->x0, dy = g->y1 - g->y0, len2 = dx * dx + dy * dy;
        if (!(len2 > 0)) {
            return false;
        }
        b->shader = C2D_SHADER_LINEAR;
        if (uniform) {
            b->gdx = dx / (len2 * m->a);
            b->gdy = dy / (len2 * m->a);
        } else {
            b->gdx = (ia * dx + ib * dy) / len2;
            b->gdy = (ic * dx + id * dy) / len2;
        }
        return true;
    }
    if (uniform) {
        b->shader = C2D_SHADER_RADIAL;
        b->inv_radius = 1.0f / (g->radius * m->a);
        return true;
    }
    float k = 1.0f / g->radius;
    b->shader = C2D_SHADER_ELLIPTIC;
    b->ia = ia * k;
    b->ib = ib * k;
    b->ic = ic * k;
    b->id = id * k;
    return true;
}

#define LUT_LAST (CANVAS2D_GRADIENT_LUT_SIZE - 1)

/* f is the offset in LUT steps plus one half; written so NaN from degenerate gradient geometry maps to entry 0. */
static inline int lut_entry(float f)
{
    return f > 0 ? (f < (float)LUT_LAST ? (int)f : LUT_LAST) : 0;
}

static inline int lut_index(float t)
{
    return lut_entry(t * LUT_LAST + 0.5f);
}

static inline float gradient_offset(const c2d_blitter_t *b, int x, int y)
{
    float px = b->gx + (float)x, py = b->gy + (float)y;
    if (b->shader == C2D_SHADER_LINEAR) {
        return px * b->gdx + py * b->gdy;
    }
    if (b->shader == C2D_SHADER_ELLIPTIC) {
        float u = b->ia * px + b->ic * py, v = b->ib * px + b->id * py;
        return sqrtf(u * u + v * v);
    }
    return sqrtf(px * px + py * py) * b->inv_radius;
}

static inline uint16_t dither565(canvas2d_color_t c, int x, int y)
{
    uint32_t d = s_bayer4[((y & 3) << 2) | (x & 3)];
    uint32_t r = c.r + (d >> 1), g = c.g + (d >> 2), bl = c.b + (d >> 1);
    r = r > 255U ? 255U : r;
    g = g > 255U ? 255U : g;
    bl = bl > 255U ? 255U : bl;
    return pack565(r, g, bl);
}

/* Blend at 8 bits per channel, then dither, so low-alpha gradients fall off smoothly instead of in bands. */
static inline uint16_t blend_dither565(uint16_t dst, canvas2d_color_t c, uint32_t a, int x, int y)
{
    uint32_t inv = 255U - a, r5 = dst >> 11, g6 = (dst >> 5) & 63U, b5 = dst & 31U;
    canvas2d_color_t mixed = {
        .r = (uint8_t)div255(c.r * a + ((r5 << 3) | (r5 >> 2)) * inv + 127U),
        .g = (uint8_t)div255(c.g * a + ((g6 << 2) | (g6 >> 4)) * inv + 127U),
        .b = (uint8_t)div255(c.b * a + ((b5 << 3) | (b5 >> 2)) * inv + 127U),
    };
    return dither565(mixed, x, y);
}

/* Per-pixel gradient compositing onto 24- and 32-bit targets; coverage is either a mask or a uniform value. */
static void blit_gradient(const c2d_blitter_t *b, int x, int y, int len, const uint8_t *mask, uint8_t uniform)
{
    canvas2d_handle_t c = b->canvas;
    const canvas2d_color_t *lut = b->gradient->lut;
    uint8_t *row = c->pixels + (size_t)y * c->stride;
    bool linear = b->shader == C2D_SHADER_LINEAR, argb = c->format == CANVAS2D_FORMAT_ARGB8888;
    float t = gradient_offset(b, x, y);
    for (int i = 0; i < len; ++i) {
        int px = x + i;
        uint32_t coverage = mask ? mask[i] : uniform;
        if (!linear && i) {
            t = gradient_offset(b, px, y);
        }
        if (coverage) {
            canvas2d_color_t color = lut[lut_index(t)];
            uint32_t a = mul255(color.a, coverage);
            if (a && argb) {
                blend8888(row + (size_t)px * 4, color, a);
            } else if (a) {
                blend888(row + (size_t)px * 3, color, a);
            }
        }
        if (linear) {
            t += b->gdx;
        }
    }
}

static void fill565(uint16_t *dst, int count, uint16_t value)
{
    if ((uint8_t)value == (uint8_t)(value >> 8)) {
        memset(dst, (uint8_t)value, (size_t)count * sizeof(*dst));
        return;
    }
    if (((uintptr_t)dst & 3U) && count) {
        *dst++ = value;
        count--;
    }
    uint32_t pair = value | ((uint32_t)value << 16);
    uint32_t *dst32 = (uint32_t *)dst;
    for (int i = 0; i < count / 2; ++i) {
        dst32[i] = pair;
    }
    if (count & 1) {
        dst[count - 1] = value;
    }
}

static inline void put_gradient565(uint16_t *dst, canvas2d_color_t color, uint32_t coverage, int x, int y)
{
    uint32_t a = mul255(color.a, coverage);
    if (a >= 255) {
        *dst = dither565(color, x, y);
    } else if (a) {
        *dst = blend_dither565(*dst, color, a, x, y);
    }
}

/* One gradient color across a row: opaque runs repeat the color's 4-pixel dither pattern. */
static void gradient_run565(uint16_t *dst, int x, int y, int len, canvas2d_color_t color, uint32_t coverage)
{
    uint32_t a = mul255(color.a, coverage);
    if (a < 255) {
        for (int i = 0; a && i < len; ++i) {
            dst[i] = blend_dither565(dst[i], color, a, x + i, y);
        }
        return;
    }
    uint16_t pattern[4];
    for (int k = 0; k < 4; ++k) {
        pattern[(x + k) & 3] = dither565(color, x + k, y);
    }
    int i = 0;
    if (((uintptr_t)dst & 3U) && len) {
        dst[0] = pattern[x & 3];
        i = 1;
    }
    int pairs = (len - i) / 2, p = x + i;
    uint32_t even = pattern[p & 3] | ((uint32_t)pattern[(p + 1) & 3] << 16);
    uint32_t odd = pattern[(p + 2) & 3] | ((uint32_t)pattern[(p + 3) & 3] << 16);
    uint32_t *dst32 = (uint32_t *)(dst + i);
    for (int k = 0; k < pairs; ++k) {
        dst32[k] = k & 1 ? odd : even;
    }
    if ((len - i) & 1) {
        dst[len - 1] = pattern[(x + len - 1) & 3];
    }
}

/*
 * RGB565 gradient compositing. Linear offsets step in LUT units along the row; radial offsets compare the squared
 * distance against the current LUT entry's bounds, which move by small steps, instead of taking a root per pixel.
 */
static C2D_HOT_O2 void blit_gradient565(const c2d_blitter_t *b, int x, int y, int len, const uint8_t *mask, uint8_t uniform)
{
    canvas2d_handle_t c = b->canvas;
    const canvas2d_color_t *lut = b->gradient->lut;
    uint16_t *dst = (uint16_t *)(c->pixels + (size_t)y * c->stride) + x;
    float px = b->gx + (float)x, py = b->gy + (float)y;
    if (b->shader == C2D_SHADER_LINEAR) {
        float f = (px * b->gdx + py * b->gdy) * LUT_LAST + 0.5f, df = b->gdx * LUT_LAST;
        if (df == 0 && !mask) {
            gradient_run565(dst, x, y, len, lut[lut_entry(f)], uniform);
            return;
        }
        for (int i = 0; i < len; ++i, f += df) {
            put_gradient565(dst + i, lut[lut_entry(f)], mask ? mask[i] : uniform, x + i, y);
        }
        return;
    }
    float k = b->inv_radius * LUT_LAST, k2 = k * k;
    if (b->shader == C2D_SHADER_ELLIPTIC || !(k2 < INFINITY)) {
        /* Squared distances would multiply zero by infinity at the center row; ellipses have no circular bounds. */
        for (int i = 0; i < len; ++i) {
            put_gradient565(dst + i, lut[lut_index(gradient_offset(b, x + i, y))], mask ? mask[i] : uniform, x + i, y);
        }
        return;
    }
    /* Entry n covers squared LUT-unit distances [(n - 0.5)^2, (n + 0.5)^2). */
    float qy = py * py * k2;
    int n = lut_entry(sqrtf(px * px * k2 + qy) + 0.5f);
    float lo = n ? ((float)n - 0.5f) * ((float)n - 0.5f) : -1.0f, hi = ((float)n + 0.5f) * ((float)n + 0.5f);
    for (int i = 0; i < len; ++i, px += 1.0f) {
        float q = px * px * k2 + qy;
        while (q >= hi && n < LUT_LAST) {
            n++;
            lo = hi;
            hi = ((float)n + 0.5f) * ((float)n + 0.5f);
        }
        while (q < lo) {
            n--;
            hi = lo;
            lo = n ? ((float)n - 0.5f) * ((float)n - 0.5f) : -1.0f;
        }
        uint32_t coverage = mask ? mask[i] : uniform;
        if (coverage) {
            put_gradient565(dst + i, lut[n], coverage, x + i, y);
        }
    }
}

/* Exact constant-alpha blend through per-channel tables. */
static void blend565_run(uint16_t *pixels, int count, canvas2d_color_t color, uint32_t a)
{
    uint8_t channels[128];
    uint32_t inv = 255U - a;
    uint32_t red = (color.r >> 3) * a + 127U, green = (color.g >> 2) * a + 127U, blue = (color.b >> 3) * a + 127U;
    for (uint32_t i = 0; i < 64; ++i) {
        channels[32 + i] = (uint8_t)div255(green + i * inv);
        if (i < 32) {
            channels[i] = (uint8_t)div255(red + i * inv);
            channels[96 + i] = (uint8_t)div255(blue + i * inv);
        }
    }
    for (int i = 0; i < count; ++i) {
        uint16_t v = pixels[i];
        pixels[i] = (uint16_t)((channels[v >> 11] << 11) | (channels[32 + ((v >> 5) & 63)] << 5) | channels[96 + (v & 31)]);
    }
}

C2D_HOT_O2 void c2d_blit_span(const c2d_blitter_t *b, int x, int y, int len, uint8_t coverage)
{
    canvas2d_handle_t c = b->canvas;
    if (b->shader != C2D_SHADER_SOLID) {
        if (c->format == CANVAS2D_FORMAT_RGB565) {
            blit_gradient565(b, x, y, len, NULL, coverage);
        } else {
            blit_gradient(b, x, y, len, NULL, coverage);
        }
        return;
    }
    uint32_t a = mul255(b->color.a, coverage);
    if (!a) {
        return;
    }
    uint8_t *row = c->pixels + (size_t)y * c->stride;
    if (c->format == CANVAS2D_FORMAT_RGB565) {
        uint16_t *dst = (uint16_t *)row + x;
        if (a >= 255) {
            fill565(dst, len, b->rgb565);
        } else if (b->dither && coverage < 255) {
            /* Full coverage is a constant blend, so only falloff runs need dithering. */
            for (int i = 0; i < len; ++i) {
                dst[i] = blend_dither565(dst[i], b->color, a, x + i, y);
            }
        } else if (len >= LUT_RUN_MIN) {
            blend565_run(dst, len, b->color, a);
        } else {
            for (int i = 0; i < len; ++i) {
                dst[i] = blend565_exact(dst[i], b->color, a);
            }
        }
        return;
    }
    if (c->format == CANVAS2D_FORMAT_ARGB8888) {
        uint8_t *dst = row + (size_t)x * 4;
        for (int i = 0; i < len; ++i, dst += 4) {
            blend8888(dst, b->color, a);
        }
        return;
    }
    uint8_t *dst = row + (size_t)x * 3;
    if (a >= 255 && b->color.r == b->color.g && b->color.g == b->color.b) {
        memset(dst, b->color.r, (size_t)len * 3);
        return;
    }
    for (int i = 0; i < len; ++i, dst += 3) {
        blend888(dst, b->color, a);
    }
}

C2D_HOT_O2 void c2d_blit_mask(const c2d_blitter_t *b, int x, int y, int len, const uint8_t *coverage)
{
    canvas2d_handle_t c = b->canvas;
    if (b->shader != C2D_SHADER_SOLID) {
        if (c->format == CANVAS2D_FORMAT_RGB565) {
            blit_gradient565(b, x, y, len, coverage, 0);
        } else {
            blit_gradient(b, x, y, len, coverage, 0);
        }
        return;
    }
    uint8_t *row = c->pixels + (size_t)y * c->stride;
    uint32_t alpha = b->color.a;
    if (c->format == CANVAS2D_FORMAT_RGB565) {
        uint16_t *dst = (uint16_t *)row + x;
        for (int i = 0; i < len; ++i) {
            uint32_t a = coverage[i] ? mul255(alpha, coverage[i]) : 0;
            if (b->dither && a && a < 255) {
                dst[i] = blend_dither565(dst[i], b->color, a, x + i, y);
            } else if (a) {
                put565(dst + i, b->rgb565, b->expanded565, a);
            }
        }
        return;
    }
    bool argb = c->format == CANVAS2D_FORMAT_ARGB8888;
    uint8_t *dst = row + (size_t)x * c->bpp;
    for (int i = 0; i < len; ++i, dst += c->bpp) {
        uint32_t a = coverage[i] ? mul255(alpha, coverage[i]) : 0;
        if (a && argb) {
            blend8888(dst, b->color, a);
        } else if (a) {
            blend888(dst, b->color, a);
        }
    }
}

void canvas2d_clear(canvas2d_handle_t handle, canvas2d_color_t color)
{
    if (!handle) {
        return;
    }
    const c2d_state_t *s = &handle->state;
    int len = s->clip_x1 - s->clip_x0;
    if (len <= 0 || s->clip_y0 >= s->clip_y1) {
        return;
    }
    uint8_t px[4];
    if (handle->format == CANVAS2D_FORMAT_RGB565) {
        uint16_t v = pack565(color.r, color.g, color.b);
        px[0] = (uint8_t)v;
        px[1] = (uint8_t)(v >> 8);
    } else {
        uint32_t a = handle->format == CANVAS2D_FORMAT_ARGB8888 ? color.a : 255U;
        px[0] = (uint8_t)mul255(color.b, a);
        px[1] = (uint8_t)mul255(color.g, a);
        px[2] = (uint8_t)mul255(color.r, a);
        px[3] = (uint8_t)a;
    }
    /* Fill the first row pixel by pixel, then copy it to the remaining rows. */
    uint8_t *first = handle->pixels + (size_t)s->clip_y0 * handle->stride + (size_t)s->clip_x0 * handle->bpp;
    size_t row_bytes = (size_t)len * handle->bpp;
    if (handle->format == CANVAS2D_FORMAT_RGB565) {
        fill565((uint16_t *)first, len, (uint16_t)(px[0] | (px[1] << 8)));
    } else {
        for (size_t i = 0; i < row_bytes; i += handle->bpp) {
            memcpy(first + i, px, (size_t)handle->bpp);
        }
    }
    for (int y = s->clip_y0 + 1; y < s->clip_y1; ++y) {
        memcpy(handle->pixels + (size_t)y * handle->stride + (size_t)s->clip_x0 * handle->bpp, first, row_bytes);
    }
    c2d_mark(handle, (float)s->clip_x0, (float)s->clip_y0, (float)s->clip_x1, (float)s->clip_y1);
}
