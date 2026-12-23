/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "canvas2d.h"
#include "canvas2d_image.h"

/* Translated coordinates beyond this magnitude lose sub-pixel precision; such shapes are not drawn. */
#define C2D_COORD_MAX 65536.0f
#define C2D_MAX_EDGES 8192
#define C2D_ARC_MAX_SEGMENTS 512
#define C2D_PI 3.14159265f
#define C2D_TWO_PI 6.2831853f

/* Keep -Os across canvas2d and promote only inner raster loops to -O2. */
#if defined(__GNUC__) && !defined(__clang__)
#define C2D_HOT_O2 __attribute__((optimize("O2")))
#else
#define C2D_HOT_O2
#endif

typedef struct {
    canvas2d_affine_t m;                    /* user coordinates to device pixels */
    int clip_x0, clip_y0, clip_x1, clip_y1; /* exclusive right/bottom, in pixels */
} c2d_state_t;

typedef struct {
    float x0, y0, x1, y1; /* y0 < y1 */
    float dir;            /* +1 for downward source edges, -1 for upward */
} c2d_edge_t;

struct canvas2d_t {
    uint8_t *pixels;
    int width, height, bpp;
    size_t stride;
    canvas2d_format_t format;
    canvas2d_dirty_cb_t dirty_cb;
    void *dirty_ctx;
    canvas2d_accel_copy_cb_t accel_copy;
    void *accel_ctx;
    c2d_state_t state;
    c2d_state_t stack[CANVAS2D_STATE_DEPTH];
    uint8_t depth;
    uint8_t *mask;       /* one row of 8-bit coverage */
    float *cells;        /* one row of signed area deltas, width + 2 entries */
    c2d_edge_t *edges;
    uint16_t *active;    /* indices of edges crossing the current row */
    size_t edge_count, edge_capacity;
    void *vertices;      /* transformed mesh vertices, grown on demand */
    size_t vertex_capacity;
};

typedef enum {
    C2D_SHADER_SOLID = 0,
    C2D_SHADER_LINEAR,
    C2D_SHADER_RADIAL,
    C2D_SHADER_ELLIPTIC, /* radial gradient under a rotating or non-uniform transform */
} c2d_shader_t;

/* A paint resolved against one canvas for the duration of one draw call. */
typedef struct {
    canvas2d_handle_t canvas;
    c2d_shader_t shader;
    bool antialias;
    bool dither; /* ordered-dither partial solid coverage on RGB565, for wide low-alpha falloffs */
    canvas2d_color_t color;
    uint16_t rgb565;
    uint32_t expanded565;
    const canvas2d_gradient_t *gradient;
    float gx, gy;   /* gradient origin in device pixels, pixel centers already applied */
    float gdx, gdy; /* linear: offset change per device pixel along x and y */
    float inv_radius;
    float ia, ib, ic, id; /* elliptic: device offset to user offset over radius, as (ia x + ic y, ib x + id y) */
} c2d_blitter_t;

static inline int c2d_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static inline float c2d_minf(float a, float b)
{
    return a < b ? a : b;
}

static inline float c2d_maxf(float a, float b)
{
    return a > b ? a : b;
}

/* Inline floor/ceil: libm versions are out-of-line calls on Xtensa. Inputs stay within C2D_COORD_MAX. */
static inline int c2d_floor(float v)
{
    int i = (int)v;
    return i - (v < (float)i);
}

static inline int c2d_ceil(float v)
{
    int i = (int)v;
    return i + (v > (float)i);
}

static inline bool c2d_in_range(float v)
{
    return v >= -C2D_COORD_MAX && v <= C2D_COORD_MAX;
}

static inline float c2d_map_x(const c2d_state_t *s, float x, float y)
{
    return s->m.a * x + s->m.c * y + s->m.e;
}

static inline float c2d_map_y(const c2d_state_t *s, float x, float y)
{
    return s->m.b * x + s->m.d * y + s->m.f;
}

/* Translation plus a positive uniform scale, m.a, keeps circles circular and rectangles axis-aligned. */
static inline bool c2d_uniform(const c2d_state_t *s)
{
    return s->m.b == 0 && s->m.c == 0 && s->m.a == s->m.d && s->m.a > 0;
}

/* Rectangles stay axis-aligned, possibly mirrored or stretched. */
static inline bool c2d_axis_aligned(const c2d_state_t *s)
{
    return s->m.b == 0 && s->m.c == 0;
}

/* Largest device length of a unit user vector. */
float c2d_stretch(const c2d_state_t *s);

/* Segments that keep a circular arc of the given device radius within the flattening tolerance. */
int c2d_arc_segments(float radius, float sweep, int limit);

/* Resolve a paint; returns false when the paint can draw nothing. */
bool c2d_blitter_init(c2d_blitter_t *b, canvas2d_handle_t canvas, const canvas2d_paint_t *paint);

/* Composite clipped pixels [x, x + len) of row y with uniform or per-pixel 8-bit coverage. */
void c2d_blit_span(const c2d_blitter_t *b, int x, int y, int len, uint8_t coverage);
void c2d_blit_mask(const c2d_blitter_t *b, int x, int y, int len, const uint8_t *coverage);

/* Report the device-space bounds of a draw, clipped, to the dirty callback. */
void c2d_mark(canvas2d_handle_t c, float x0, float y0, float x1, float y1);

static inline uint8_t c2d_quantize(const c2d_blitter_t *b, float coverage)
{
    if (!b->antialias) {
        return coverage >= 0.5f ? 255 : 0;
    }
    return coverage <= 0.0f ? 0 : coverage >= 1.0f ? 255 : (uint8_t)(coverage * 255.0f + 0.5f);
}

/*
 * Row writer: shapes emit pixels left to right; contiguous edge pixels gather into the canvas mask row,
 * uniform runs go straight to the compositor.
 */
typedef struct {
    const c2d_blitter_t *b;
    uint8_t *mask;
    int y, x0, len, clip_x0, clip_x1;
} c2d_row_t;

static inline void c2d_row_begin(c2d_row_t *row, const c2d_blitter_t *b, int y)
{
    row->b = b;
    row->mask = b->canvas->mask;
    row->y = y;
    row->len = 0;
    row->x0 = 0;
    row->clip_x0 = b->canvas->state.clip_x0;
    row->clip_x1 = b->canvas->state.clip_x1;
}

static inline void c2d_row_flush(c2d_row_t *row)
{
    if (row->len) {
        c2d_blit_mask(row->b, row->x0, row->y, row->len, row->mask);
        row->len = 0;
    }
}

static inline void c2d_row_pixel_q(c2d_row_t *row, int x, uint8_t q)
{
    if (x < row->clip_x0 || x >= row->clip_x1) {
        return;
    }
    if (row->len && x != row->x0 + row->len) {
        c2d_row_flush(row);
    }
    if (!row->len) {
        row->x0 = x;
    }
    row->mask[row->len++] = q;
}

static inline void c2d_row_pixel(c2d_row_t *row, int x, float coverage)
{
    c2d_row_pixel_q(row, x, c2d_quantize(row->b, coverage));
}

static inline void c2d_row_run_q(c2d_row_t *row, int x0, int x1, uint8_t q)
{
    x0 = x0 < row->clip_x0 ? row->clip_x0 : x0;
    x1 = x1 > row->clip_x1 ? row->clip_x1 : x1;
    if (x0 >= x1 || !q) {
        return;
    }
    c2d_row_flush(row);
    c2d_blit_span(row->b, x0, row->y, x1 - x0, q);
}

static inline void c2d_row_run(c2d_row_t *row, int x0, int x1, float coverage)
{
    c2d_row_run_q(row, x0, x1, c2d_quantize(row->b, coverage));
}

/* Premultiplied 8-bit color passed from image sampling to compositing. */
typedef struct {
    uint8_t r, g, b, a;
} c2d_premul_t;

static inline uint32_t c2d_mul255(uint32_t a, uint32_t b)
{
    uint32_t v = a * b + 128U;
    return (v + (v >> 8)) >> 8;
}

/* Exact x / 255 for x in [0, 65534]. */
static inline uint32_t c2d_div255(uint32_t x)
{
    return (x * 0x8081U) >> 23;
}

static inline uint16_t c2d_pack565(uint32_t r, uint32_t g, uint32_t b)
{
    return (uint16_t)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
}

static inline c2d_premul_t c2d_read_pixel(const uint8_t *p, canvas2d_image_format_t format)
{
    c2d_premul_t c = {.a = 255};
    if (format == CANVAS2D_IMAGE_RGB565) {
        uint32_t v = p[0] | ((uint32_t)p[1] << 8), r = v >> 11, g = (v >> 5) & 63U, b = v & 31U;
        c.r = (uint8_t)((r << 3) | (r >> 2));
        c.g = (uint8_t)((g << 2) | (g >> 4));
        c.b = (uint8_t)((b << 3) | (b >> 2));
    } else if (format == CANVAS2D_IMAGE_RGBA8888) {
        // Premultiply before interpolation so hidden colors cannot bleed across edges.
        c.a = p[3];
        c.r = c2d_mul255(p[0], c.a);
        c.g = c2d_mul255(p[1], c.a);
        c.b = c2d_mul255(p[2], c.a);
    } else if (format == CANVAS2D_IMAGE_RGB888) {
        c.r = p[0];
        c.g = p[1];
        c.b = p[2];
    } else {
        c.b = p[0];
        c.g = p[1];
        c.r = p[2];
        c.a = format == CANVAS2D_IMAGE_ARGB8888 ? p[3] : 255;
    }
    return c;
}

/* Source-over of a premultiplied color onto one target pixel. */
static inline void c2d_put_premul(uint8_t *dst, canvas2d_format_t format, c2d_premul_t s)
{
    if (s.a == 0) {
        return;
    }
    uint32_t inv = 255U - s.a;
    if (format == CANVAS2D_FORMAT_RGB565) {
        uint16_t *d = (uint16_t *)dst;
        if (inv) {
            uint32_t v = *d, r = v >> 11, g = (v >> 5) & 63U, b = v & 31U;
            s.r = (uint8_t)(s.r + c2d_div255(((r << 3) | (r >> 2)) * inv + 127U));
            s.g = (uint8_t)(s.g + c2d_div255(((g << 2) | (g >> 4)) * inv + 127U));
            s.b = (uint8_t)(s.b + c2d_div255(((b << 3) | (b >> 2)) * inv + 127U));
        }
        *d = c2d_pack565(s.r, s.g, s.b);
        return;
    }
    dst[0] = (uint8_t)(s.b + c2d_div255(dst[0] * inv + 127U));
    dst[1] = (uint8_t)(s.g + c2d_div255(dst[1] * inv + 127U));
    dst[2] = (uint8_t)(s.r + c2d_div255(dst[2] * inv + 127U));
    if (format == CANVAS2D_FORMAT_ARGB8888) {
        dst[3] = (uint8_t)(s.a + c2d_div255(dst[3] * inv + 127U));
    }
}

/* Source-over of premultiplied 0xAARRGGBB (a > 0) onto RGB565. Red and blue share one multiply;
 * (d * (255 - a) + 255) >> 8 stays within one 8-bit step of d * (255 - a) / 255 and never overflows a channel. */
static inline uint16_t c2d_over565(uint16_t d, uint32_t p)
{
    uint32_t a = p >> 24;
    if (a != 255) {
        uint32_t inv = 255U - a, r = d >> 11, g = (d >> 5) & 63U, b = d & 31U;
        uint32_t rb = ((((r << 3) | (r >> 2)) << 16) | ((b << 3) | (b >> 2))) * inv + 0x00FF00FFU;
        uint32_t gg = ((g << 2) | (g >> 4)) * inv + 255U;
        p += ((rb >> 8) & 0x00FF00FFU) + (gg & 0xFF00U);
    }
    return (uint16_t)(((p >> 8) & 0xF800U) | ((p >> 5) & 0x07E0U) | ((p >> 3) & 0x001FU));
}

/* Validate an image buffer; returns ESP_OK with its bytes per pixel and row stride. */
esp_err_t c2d_image_layout(const canvas2d_image_t *image, int *bpp, size_t *stride);

/* Polygon rasterizer: collect edges in device pixels, then fill them with the nonzero rule. */
void c2d_raster_reset(canvas2d_handle_t c);
esp_err_t c2d_raster_edge(canvas2d_handle_t c, float x0, float y0, float x1, float y1);
esp_err_t c2d_raster_polygon(canvas2d_handle_t c, const float *xy, size_t count);
void c2d_raster_fill(canvas2d_handle_t c, const c2d_blitter_t *b);
esp_err_t c2d_raster_clip_edge(c2d_edge_t **edges, size_t *count, size_t *capacity,
                               float left, float top, float right, float bottom,
                               float x0, float y0, float x1, float y1);
esp_err_t c2d_raster_alpha(c2d_edge_t *edges, size_t count, int width, int height, uint8_t *alpha);

/*
 * Outline builder for rotating or non-uniform transforms: contours in user coordinates become device edges.
 * Contours of one fill should share an orientation so that overlaps unite; holes run the other way.
 */
typedef struct {
    canvas2d_handle_t canvas;
    float stretch;
    float sx, sy, px, py; /* device start and current point of the open contour */
    float ux, uy;         /* user current point, the start of the next curve */
    bool open;
    bool outside; /* a point left the coordinate range; nothing is drawn */
    esp_err_t err;
} c2d_outline_t;

void c2d_outline_begin(c2d_outline_t *o, canvas2d_handle_t c);
void c2d_outline_move_to(c2d_outline_t *o, float x, float y);
void c2d_outline_line_to(c2d_outline_t *o, float x, float y);
void c2d_outline_quad_to(c2d_outline_t *o, float cx, float cy, float x, float y);
void c2d_outline_cubic_to(c2d_outline_t *o, float c1x, float c1y, float c2x, float c2y, float x, float y);
/* Circular arc around (cx, cy) from angle a0 by sweep radians, joined to the current point if a contour is open. */
void c2d_outline_arc(c2d_outline_t *o, float cx, float cy, float radius, float a0, float sweep);
/* Closed polygon from interleaved points, emitted with positive signed area. */
void c2d_outline_polygon(c2d_outline_t *o, const float *xy, int n);
void c2d_outline_close(c2d_outline_t *o);
/* Close the open contour and fill everything with the nonzero rule. */
esp_err_t c2d_outline_fill(c2d_outline_t *o, const c2d_blitter_t *b);

/* Analytic convex polygon fill in device pixels; returns false if the polygon is not convex. */
#define C2D_CONVEX_MAX_POINTS 8
bool c2d_fill_convex(const c2d_blitter_t *b, const float *xy, int count);
