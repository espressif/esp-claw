/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_mesh.h"

#include <stdlib.h>
#include <string.h>
#include "canvas2d_priv.h"

#define SUBPIXEL_BITS 4
#define SUBPIXEL (1 << SUBPIXEL_BITS)
/* Clipping x and y to +-GUARD * w keeps snapped coordinates small enough for exact int64 edge functions. */
#define GUARD 4.0f
#define CLIP_PLANES 6
#define CLIP_MAX_VERTICES (3 + CLIP_PLANES)
#define DEPTH_SCALE 65535.0f
#define ALPHA_CUTOFF 128
#define UV_LIMIT 1e6f
#define MIN_W 1e-6f /* clip w at or below this cannot be projected */

/* Clip-space vertex with the attributes interpolated across triangles. */
enum { V_X, V_Y, V_Z, V_W, V_R, V_G, V_B, V_U, V_V, V_FOG, V_COUNT };
/* Screen-space plane attributes; texture coordinates are divided by w for perspective correction. */
enum { A_Z, A_Q, A_S, A_T, A_R, A_G, A_B, A_FOG, A_COUNT };

typedef struct {
    float v[V_COUNT];
} vertex_t;

void canvas2d_mat4_identity(canvas2d_mat4_t *out)
{
    memset(out, 0, sizeof(*out));
    out->m[0] = out->m[5] = out->m[10] = out->m[15] = 1.0f;
}

void canvas2d_mat4_multiply(canvas2d_mat4_t *out, const canvas2d_mat4_t *a, const canvas2d_mat4_t *b)
{
    canvas2d_mat4_t r;
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) {
                sum += a->m[k * 4 + row] * b->m[col * 4 + k];
            }
            r.m[col * 4 + row] = sum;
        }
    }
    *out = r;
}

void canvas2d_mat4_translate(canvas2d_mat4_t *m, float x, float y, float z)
{
    canvas2d_mat4_t t;
    canvas2d_mat4_identity(&t);
    t.m[12] = x;
    t.m[13] = y;
    t.m[14] = z;
    canvas2d_mat4_multiply(m, m, &t);
}

esp_err_t canvas2d_mat4_rotate(canvas2d_mat4_t *m, float radians, float x, float y, float z)
{
    float len = sqrtf(x * x + y * y + z * z);
    if (!(len > 0) || !isfinite(len) || !isfinite(radians)) {
        return ESP_ERR_INVALID_ARG;
    }
    x /= len;
    y /= len;
    z /= len;
    float c = cosf(radians), s = sinf(radians), t = 1.0f - c;
    canvas2d_mat4_t r;
    canvas2d_mat4_identity(&r);
    r.m[0] = t * x * x + c;
    r.m[1] = t * x * y + s * z;
    r.m[2] = t * x * z - s * y;
    r.m[4] = t * x * y - s * z;
    r.m[5] = t * y * y + c;
    r.m[6] = t * y * z + s * x;
    r.m[8] = t * x * z + s * y;
    r.m[9] = t * y * z - s * x;
    r.m[10] = t * z * z + c;
    canvas2d_mat4_multiply(m, m, &r);
    return ESP_OK;
}

void canvas2d_mat4_scale(canvas2d_mat4_t *m, float x, float y, float z)
{
    canvas2d_mat4_t s;
    canvas2d_mat4_identity(&s);
    s.m[0] = x;
    s.m[5] = y;
    s.m[10] = z;
    canvas2d_mat4_multiply(m, m, &s);
}

esp_err_t canvas2d_mat4_perspective(canvas2d_mat4_t *out, float fovy, float aspect, float near, float far)
{
    if (!(fovy > 0 && fovy < C2D_PI) || !(aspect > 0) || !(near > 0) || !(far > near) || !isfinite(aspect) ||
            !isfinite(far)) {
        return ESP_ERR_INVALID_ARG;
    }
    float f = 1.0f / tanf(fovy * 0.5f);
    memset(out, 0, sizeof(*out));
    out->m[0] = f / aspect;
    out->m[5] = f;
    out->m[10] = (far + near) / (near - far);
    out->m[11] = -1.0f;
    out->m[14] = 2.0f * far * near / (near - far);
    return ESP_OK;
}

static float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(float out[3], const float a[3], const float b[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static bool normalize3(float v[3])
{
    float len = sqrtf(dot3(v, v));
    if (!(len > 1e-12f) || !isfinite(len)) {
        return false;
    }
    v[0] /= len;
    v[1] /= len;
    v[2] /= len;
    return true;
}

esp_err_t canvas2d_mat4_look_at(canvas2d_mat4_t *out, const float eye[3], const float target[3], const float up[3])
{
    float f[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]}, s[3], u[3];
    if (!normalize3(f)) {
        return ESP_ERR_INVALID_ARG;
    }
    cross3(s, f, up);
    if (!normalize3(s)) {
        return ESP_ERR_INVALID_ARG;
    }
    cross3(u, s, f);
    canvas2d_mat4_identity(out);
    for (int i = 0; i < 3; ++i) {
        out->m[i * 4] = s[i];
        out->m[i * 4 + 1] = u[i];
        out->m[i * 4 + 2] = -f[i];
    }
    out->m[12] = -dot3(s, eye);
    out->m[13] = -dot3(u, eye);
    out->m[14] = dot3(f, eye);
    return ESP_OK;
}

static void transform_point(const canvas2d_mat4_t *m, const float p[3], float out[4])
{
    for (int row = 0; row < 4; ++row) {
        out[row] = m->m[row] * p[0] + m->m[4 + row] * p[1] + m->m[8 + row] * p[2] + m->m[12 + row];
    }
}

static void transform_direction(const canvas2d_mat4_t *m, const float d[3], float out[3])
{
    for (int row = 0; row < 3; ++row) {
        out[row] = m->m[row] * d[0] + m->m[4 + row] * d[1] + m->m[8 + row] * d[2];
    }
}

static float plane_distance(const vertex_t *p, int plane)
{
    const float *v = p->v;
    switch (plane) {
    case 0: return v[V_Z] + v[V_W];
    case 1: return v[V_W] - v[V_Z];
    case 2: return v[V_X] + GUARD * v[V_W];
    case 3: return GUARD * v[V_W] - v[V_X];
    case 4: return v[V_Y] + GUARD * v[V_W];
    default: return GUARD * v[V_W] - v[V_Y];
    }
}

static unsigned outcode(const vertex_t *p)
{
    unsigned code = 0;
    for (int plane = 0; plane < CLIP_PLANES; ++plane) {
        code |= plane_distance(p, plane) < 0 ? 1U << plane : 0;
    }
    return code;
}

/* Sutherland-Hodgman against every plane any vertex lies outside of; returns the vertex count. */
static int clip_polygon(vertex_t *poly, unsigned planes)
{
    vertex_t scratch[CLIP_MAX_VERTICES], *in = poly, *out = scratch;
    int count = 3;
    for (int plane = 0; plane < CLIP_PLANES && count >= 3; ++plane) {
        if (!(planes & (1U << plane))) {
            continue;
        }
        int n = 0;
        for (int i = 0; i < count; ++i) {
            const vertex_t *a = &in[i], *b = &in[(i + 1) % count];
            float da = plane_distance(a, plane), db = plane_distance(b, plane);
            if (da >= 0) {
                out[n++] = *a;
            }
            if ((da >= 0) != (db >= 0)) {
                float t = da / (da - db);
                for (int k = 0; k < V_COUNT; ++k) {
                    out[n].v[k] = a->v[k] + (b->v[k] - a->v[k]) * t;
                }
                n++;
            }
        }
        vertex_t *swap = in;
        in = out;
        out = swap;
        count = n;
    }
    if (in != poly) {
        memcpy(poly, in, sizeof(*poly) * (size_t)count);
    }
    return count;
}

typedef struct {
    canvas2d_handle_t canvas;
    const canvas2d_mesh_options_t *options;
    canvas2d_cull_t cull;
    float vx, vy, vw, vh;
    int clip_x0, clip_y0, clip_x1, clip_y1;
    const uint8_t *texels;
    size_t texture_stride;
    int texture_bpp, texture_width, texture_height;
    float fog[3];
    size_t drawn;
    int dirty_x0, dirty_y0, dirty_x1, dirty_y1;
} raster_t;

static inline int64_t floor_div(int64_t v, int64_t d)
{
    int64_t q = v / d;
    return q - (v % d != 0 && v < 0);
}

static inline int64_t ceil_div(int64_t v, int64_t d)
{
    int64_t q = v / d;
    return q + (v % d != 0 && v > 0);
}

/* Repeat a texture coordinate before scaling, so large UVs never overflow the integer conversion. */
static inline int texel_index(float t, int size)
{
    t -= floorf(t);
    int i = (int)(t * (float)size);
    return i < size ? i : size - 1;
}

static inline __attribute__((always_inline)) void write_pixel(uint8_t *dst, canvas2d_format_t format, uint32_t r,
                                                              uint32_t g, uint32_t b)
{
    if (format == CANVAS2D_FORMAT_RGB565) {
        *(uint16_t *)dst = c2d_pack565(r, g, b);
        return;
    }
    dst[0] = (uint8_t)b;
    dst[1] = (uint8_t)g;
    dst[2] = (uint8_t)r;
    if (format == CANVAS2D_FORMAT_ARGB8888) {
        dst[3] = 255;
    }
}

/*
 * Exact edge walk from the upper vertex down: x is the first pixel whose center lies at or right of the edge on the
 * current row. Shared edges walk the same direction from the same endpoints, so neighbours neither gap nor overlap.
 */
typedef struct {
    int x, step;
    int32_t rem, step_rem, den;
} edge_walk_t;

static void edge_init(edge_walk_t *e, int64_t xa, int64_t ya, int64_t xb, int64_t yb, int y)
{
    int64_t dx = xb - xa, dy = yb - ya, den = dy * SUBPIXEL, center = (int64_t)y * SUBPIXEL + SUBPIXEL / 2;
    /* x = ceil(n / den) where n / den is the edge crossing, in pixels, minus half a pixel. */
    int64_t n = xa * dy + (center - ya) * dx - (SUBPIXEL / 2) * dy;
    int64_t q = ceil_div(n, den), step = dx * SUBPIXEL, a = floor_div(step, den);
    e->x = (int)q;
    e->rem = (int32_t)(q * den - n);
    e->step = (int)a;
    e->step_rem = (int32_t)(step - a * den);
    e->den = (int32_t)den;
}

static inline void edge_step(edge_walk_t *e)
{
    e->x += e->step;
    e->rem -= e->step_rem;
    if (e->rem < 0) {
        e->rem += e->den;
        e->x++;
    }
}

/* Fixed-point span attributes: depth carries 8 fraction bits over the 16-bit range, colors 16 bits. */
#define Z_SCALE (DEPTH_SCALE * 256.0f)
#define COLOR_SCALE 65536.0f
#define FIXED_LIMIT 1e9f

static inline int32_t to_fixed(float v, float scale)
{
    return (int32_t)c2d_maxf(-FIXED_LIMIT, c2d_minf(FIXED_LIMIT, v * scale));
}

static inline bool channel_in_range(int32_t start, int32_t step, int n)
{
    int64_t end = (int64_t)start + (int64_t)step * (n - 1);
    const int64_t hi = 256LL * (int64_t)COLOR_SCALE;
    return start >= 0 && start < hi && end >= 0 && end < hi;
}

typedef struct {
    float base[A_COUNT]; /* attribute at the center of pixel (0, 0) */
    float ddx[A_COUNT], ddy[A_COUNT];
} planes_t;

static inline __attribute__((always_inline)) void span_color(const planes_t *p, uint8_t *dst, uint16_t *zrow, int x,
                                                             int y, int n, canvas2d_format_t format, int bpp)
{
    float fx = (float)x, fy = (float)y;
    int32_t z = to_fixed(p->base[A_Z] + p->ddx[A_Z] * fx + p->ddy[A_Z] * fy, Z_SCALE), dz = to_fixed(p->ddx[A_Z], Z_SCALE);
    int32_t r = to_fixed(p->base[A_R] + p->ddx[A_R] * fx + p->ddy[A_R] * fy + 0.5f, COLOR_SCALE);
    int32_t g = to_fixed(p->base[A_G] + p->ddx[A_G] * fx + p->ddy[A_G] * fy + 0.5f, COLOR_SCALE);
    int32_t b = to_fixed(p->base[A_B] + p->ddx[A_B] * fx + p->ddy[A_B] * fy + 0.5f, COLOR_SCALE);
    int32_t dr = to_fixed(p->ddx[A_R], COLOR_SCALE), dg = to_fixed(p->ddx[A_G], COLOR_SCALE), db = to_fixed(p->ddx[A_B], COLOR_SCALE);
    /* Linear channels stay in range across the span when both ends do, so the per-pixel clamps can go. */
    bool clamp = !channel_in_range(r, dr, n) || !channel_in_range(g, dg, n) || !channel_in_range(b, db, n);
    for (int i = 0; i < n; ++i, dst += bpp) {
        /* Rounding just outside [0, 1] wraps to a huge depth and fails the test. */
        uint32_t zv = (uint32_t)z >> 8;
        if (!zrow || zv < zrow[i]) {
            if (zrow) {
                zrow[i] = (uint16_t)zv;
            }
            if (clamp) {
                write_pixel(dst, format, (uint32_t)c2d_clampi(r >> 16, 0, 255), (uint32_t)c2d_clampi(g >> 16, 0, 255),
                            (uint32_t)c2d_clampi(b >> 16, 0, 255));
            } else {
                write_pixel(dst, format, (uint32_t)r >> 16, (uint32_t)g >> 16, (uint32_t)b >> 16);
            }
        }
        z += dz;
        r += dr;
        g += dg;
        b += db;
    }
}

static inline __attribute__((always_inline)) void span_texture(const raster_t *rs, const planes_t *p, uint8_t *dst,
                                                               uint16_t *zrow, int x, int y, int n,
                                                               canvas2d_format_t format, int bpp)
{
    const canvas2d_mesh_options_t *opt = rs->options;
    bool argb = opt->texture->format == CANVAS2D_IMAGE_ARGB8888;
    float a[A_COUNT];
    for (int k = 0; k < A_COUNT; ++k) {
        a[k] = p->base[k] + p->ddx[k] * (float)x + p->ddy[k] * (float)y;
    }
    for (int i = 0; i < n; ++i, dst += bpp) {
        float z = a[A_Z];
        uint16_t z16 = z <= 0 ? 0 : z >= 1.0f ? 0xFFFF : (uint16_t)(z * DEPTH_SCALE);
        if (!zrow || z16 < zrow[i]) {
            float w = 1.0f / a[A_Q];
            int tu = texel_index(a[A_S] * w, rs->texture_width), tv = texel_index(a[A_T] * w, rs->texture_height);
            c2d_premul_t t = c2d_read_pixel(rs->texels + (size_t)tv * rs->texture_stride + (size_t)tu * rs->texture_bpp,
                                            opt->texture->format);
            if (!argb || t.a >= ALPHA_CUTOFF) {
                float unpremul = argb ? 1.0f / (float)t.a : 1.0f / 255.0f;
                float r = a[A_R] * (float)t.r * unpremul, g = a[A_G] * (float)t.g * unpremul, b = a[A_B] * (float)t.b * unpremul;
                if (opt->fog) {
                    float f = c2d_maxf(0.0f, c2d_minf(1.0f, a[A_FOG]));
                    r += (rs->fog[0] - r) * f;
                    g += (rs->fog[1] - g) * f;
                    b += (rs->fog[2] - b) * f;
                }
                write_pixel(dst, format, (uint32_t)c2d_clampi((int)(r + 0.5f), 0, 255),
                            (uint32_t)c2d_clampi((int)(g + 0.5f), 0, 255), (uint32_t)c2d_clampi((int)(b + 0.5f), 0, 255));
                if (zrow) {
                    zrow[i] = z16;
                }
            }
        }
        for (int k = 0; k < A_COUNT; ++k) {
            a[k] += p->ddx[k];
        }
    }
}

static void raster_span(raster_t *rs, const planes_t *p, int y, int x0, int x1)
{
    x0 = x0 > rs->clip_x0 ? x0 : rs->clip_x0;
    x1 = x1 < rs->clip_x1 ? x1 : rs->clip_x1;
    if (x0 >= x1) {
        return;
    }
    canvas2d_handle_t c = rs->canvas;
    uint8_t *dst = c->pixels + (size_t)y * c->stride + (size_t)x0 * c->bpp;
    canvas2d_depth_t *depth = rs->options->depth;
    uint16_t *zrow = depth ? depth->values + (size_t)y * (size_t)depth->width + x0 : NULL;
    int n = x1 - x0;
    /* RGB565 panels get a branch-free loop; other targets share one to keep code size down. */
    bool rgb565 = c->format == CANVAS2D_FORMAT_RGB565;
    if (rs->options->texture) {
        if (rgb565) {
            span_texture(rs, p, dst, zrow, x0, y, n, CANVAS2D_FORMAT_RGB565, 2);
        } else {
            span_texture(rs, p, dst, zrow, x0, y, n, c->format, c->bpp);
        }
    } else if (rgb565) {
        span_color(p, dst, zrow, x0, y, n, CANVAS2D_FORMAT_RGB565, 2);
    } else {
        span_color(p, dst, zrow, x0, y, n, c->format, c->bpp);
    }
    rs->dirty_x0 = x0 < rs->dirty_x0 ? x0 : rs->dirty_x0;
    rs->dirty_x1 = x1 > rs->dirty_x1 ? x1 : rs->dirty_x1;
    rs->dirty_y0 = y < rs->dirty_y0 ? y : rs->dirty_y0;
    rs->dirty_y1 = y + 1 > rs->dirty_y1 ? y + 1 : rs->dirty_y1;
}

static void raster_triangle(raster_t *rs, const vertex_t *tri[3])
{
    float attr[3][A_COUNT];
    int64_t X[3], Y[3];
    for (int i = 0; i < 3; ++i) {
        if (!(tri[i]->v[V_W] > MIN_W)) {
            return;
        }
    }
    bool premix_fog = rs->options->fog && !rs->options->texture;
    for (int i = 0; i < 3; ++i) {
        const float *v = tri[i]->v;
        float q = 1.0f / v[V_W];
        X[i] = c2d_floor((rs->vx + (v[V_X] * q * 0.5f + 0.5f) * rs->vw) * SUBPIXEL + 0.5f);
        Y[i] = c2d_floor((rs->vy + (0.5f - v[V_Y] * q * 0.5f) * rs->vh) * SUBPIXEL + 0.5f);
        attr[i][A_Z] = v[V_Z] * q * 0.5f + 0.5f;
        attr[i][A_Q] = q;
        attr[i][A_S] = v[V_U] * q;
        attr[i][A_T] = v[V_V] * q;
        attr[i][A_FOG] = c2d_maxf(0.0f, c2d_minf(1.0f, v[V_FOG]));
        /* Untextured fog is linear in color, so it is applied per vertex. */
        float f = premix_fog ? attr[i][A_FOG] : 0.0f;
        attr[i][A_R] = v[V_R] + (rs->fog[0] - v[V_R]) * f;
        attr[i][A_G] = v[V_G] + (rs->fog[1] - v[V_G]) * f;
        attr[i][A_B] = v[V_B] + (rs->fog[2] - v[V_B]) * f;
    }
    int64_t area2 = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
    /* Counter-clockwise in y-up clip space is clockwise, negative area, on the y-down screen. */
    bool front = area2 < 0;
    if (area2 == 0 || (rs->cull == CANVAS2D_CULL_BACK && !front) || (rs->cull == CANVAS2D_CULL_FRONT && front)) {
        return;
    }
    int top = 0, mid = 1, bottom = 2, swap;
    if (Y[top] > Y[mid]) {
        swap = top;
        top = mid;
        mid = swap;
    }
    if (Y[mid] > Y[bottom]) {
        swap = mid;
        mid = bottom;
        bottom = swap;
    }
    if (Y[top] > Y[mid]) {
        swap = top;
        top = mid;
        mid = swap;
    }
    /* First rows whose pixel centers lie at or below each vertex. */
    int y_top = (int)ceil_div(Y[top] - SUBPIXEL / 2, SUBPIXEL), y_mid = (int)ceil_div(Y[mid] - SUBPIXEL / 2, SUBPIXEL);
    int y_bottom = (int)ceil_div(Y[bottom] - SUBPIXEL / 2, SUBPIXEL);
    int y = y_top > rs->clip_y0 ? y_top : rs->clip_y0, y_end = y_bottom < rs->clip_y1 ? y_bottom : rs->clip_y1;
    if (y >= y_end) {
        return;
    }
    planes_t p;
    float fx[3], fy[3];
    for (int i = 0; i < 3; ++i) {
        fx[i] = (float)X[i] / SUBPIXEL;
        fy[i] = (float)Y[i] / SUBPIXEL;
    }
    float area = (fx[1] - fx[0]) * (fy[2] - fy[0]) - (fx[2] - fx[0]) * (fy[1] - fy[0]);
    for (int k = 0; k < A_COUNT; ++k) {
        float d1 = attr[1][k] - attr[0][k], d2 = attr[2][k] - attr[0][k];
        p.ddx[k] = (d1 * (fy[2] - fy[0]) - d2 * (fy[1] - fy[0])) / area;
        p.ddy[k] = (d2 * (fx[1] - fx[0]) - d1 * (fx[2] - fx[0])) / area;
        p.base[k] = attr[0][k] + p.ddx[k] * (0.5f - fx[0]) + p.ddy[k] * (0.5f - fy[0]);
    }
    /* The long edge is on the left when the middle vertex lies to its right. */
    bool long_left = (X[mid] - X[top]) * (Y[bottom] - Y[top]) > (X[bottom] - X[top]) * (Y[mid] - Y[top]);
    edge_walk_t long_edge, short_edge;
    edge_init(&long_edge, X[top], Y[top], X[bottom], Y[bottom], y);
    int upper_end = y_mid < y_end ? y_mid : y_end;
    if (y < upper_end) {
        edge_init(&short_edge, X[top], Y[top], X[mid], Y[mid], y);
        for (; y < upper_end; ++y) {
            raster_span(rs, &p, y, long_left ? long_edge.x : short_edge.x, long_left ? short_edge.x : long_edge.x);
            edge_step(&long_edge);
            edge_step(&short_edge);
        }
    }
    if (y < y_end) {
        edge_init(&short_edge, X[mid], Y[mid], X[bottom], Y[bottom], y);
        for (; y < y_end; ++y) {
            raster_span(rs, &p, y, long_left ? long_edge.x : short_edge.x, long_left ? short_edge.x : long_edge.x);
            edge_step(&long_edge);
            edge_step(&short_edge);
        }
    }
    rs->drawn++;
}

static bool finite_matrix(const canvas2d_mat4_t *m)
{
    for (int i = 0; i < 16; ++i) {
        if (!isfinite(m->m[i])) {
            return false;
        }
    }
    return true;
}

static esp_err_t validate(canvas2d_handle_t c, const canvas2d_mesh_t *mesh, const canvas2d_mesh_options_t *o)
{
    if (!mesh->positions || mesh->index_count % 3 || !finite_matrix(&o->model) || !finite_matrix(&o->view_projection) ||
            o->cull < CANVAS2D_CULL_BACK || o->cull > CANVAS2D_CULL_FRONT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mesh->vertex_count > CANVAS2D_MESH_MAX_VERTICES) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!mesh->indices && mesh->vertex_count % 3) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; mesh->indices && i < mesh->index_count; ++i) {
        if (mesh->indices[i] >= mesh->vertex_count) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (!isfinite(o->viewport[i])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (o->depth && (!o->depth->values || o->depth->width != c->width || o->depth->height != c->height)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (o->fog && !(o->fog_far > o->fog_near && isfinite(o->fog_near) && isfinite(o->fog_far))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (o->texture) {
        int bpp;
        size_t stride;
        esp_err_t err = c2d_image_layout(o->texture, &bpp, &stride);
        if (err != ESP_OK) {
            return err;
        }
        if (!mesh->uvs) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}

/* Transform every vertex once into clip space with its lit color, texture coordinates and fog factor. */
static esp_err_t shade_vertices(const canvas2d_mesh_t *mesh, const canvas2d_mesh_options_t *o, const float light[3],
                                vertex_t *out)
{
    canvas2d_mat4_t mvp;
    canvas2d_mat4_multiply(&mvp, &o->view_projection, &o->model);
    for (size_t i = 0; i < mesh->vertex_count; ++i) {
        const float *p = mesh->positions + i * 3;
        float *v = out[i].v;
        if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2])) {
            return ESP_ERR_INVALID_ARG;
        }
        transform_point(&mvp, p, v);
        canvas2d_color_t vc = mesh->colors ? mesh->colors[i] : (canvas2d_color_t) {
            255, 255, 255, 255
        };
        float shade[3] = {1.0f, 1.0f, 1.0f};
        if (o->lighting && mesh->normals) {
            float n[3];
            transform_direction(&o->model, mesh->normals + i * 3, n);
            float ndotl = normalize3(n) ? c2d_maxf(0.0f, dot3(n, light)) : 0.0f;
            shade[0] = (o->ambient.r + o->light_color.r * ndotl) / 255.0f;
            shade[1] = (o->ambient.g + o->light_color.g * ndotl) / 255.0f;
            shade[2] = (o->ambient.b + o->light_color.b * ndotl) / 255.0f;
        }
        v[V_R] = o->color.r * vc.r / 255.0f * shade[0];
        v[V_G] = o->color.g * vc.g / 255.0f * shade[1];
        v[V_B] = o->color.b * vc.b / 255.0f * shade[2];
        v[V_U] = mesh->uvs ? mesh->uvs[i * 2] : 0;
        v[V_V] = mesh->uvs ? mesh->uvs[i * 2 + 1] : 0;
        if (!(v[V_U] >= -UV_LIMIT && v[V_U] <= UV_LIMIT && v[V_V] >= -UV_LIMIT && v[V_V] <= UV_LIMIT)) {
            return ESP_ERR_INVALID_ARG;
        }
        v[V_FOG] = o->fog ? (v[V_W] - o->fog_near) / (o->fog_far - o->fog_near) : 0;
    }
    return ESP_OK;
}

static void flat_shade(const canvas2d_mesh_t *mesh, const canvas2d_mesh_options_t *o, const float light[3],
                       const unsigned idx[3], vertex_t tri[3])
{
    const float *p0 = mesh->positions + idx[0] * 3, *p1 = mesh->positions + idx[1] * 3, *p2 = mesh->positions + idx[2] * 3;
    float e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]}, e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
    float face[3], n[3];
    cross3(face, e1, e2);
    transform_direction(&o->model, face, n);
    float ndotl = normalize3(n) ? c2d_maxf(0.0f, dot3(n, light)) : 0.0f;
    float shade[3] = {
        (o->ambient.r + o->light_color.r * ndotl) / 255.0f,
        (o->ambient.g + o->light_color.g * ndotl) / 255.0f,
        (o->ambient.b + o->light_color.b * ndotl) / 255.0f,
    };
    for (int i = 0; i < 3; ++i) {
        tri[i].v[V_R] *= shade[0];
        tri[i].v[V_G] *= shade[1];
        tri[i].v[V_B] *= shade[2];
    }
}

esp_err_t canvas2d_draw_mesh(canvas2d_handle_t handle, const canvas2d_mesh_t *mesh,
                             const canvas2d_mesh_options_t *options, size_t *ret_triangles)
{
    if (!handle || !mesh || !options) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ret_triangles) {
        *ret_triangles = 0;
    }
    const canvas2d_mesh_options_t *o = options;
    esp_err_t err = validate(handle, mesh, o);
    if (err != ESP_OK) {
        return err;
    }
    float light[3] = {o->light_direction[0], o->light_direction[1], o->light_direction[2]};
    if (o->lighting && !normalize3(light)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t triangles = (mesh->indices ? mesh->index_count : mesh->vertex_count) / 3;
    if (!triangles) {
        return ESP_OK;
    }
    if (mesh->vertex_count > handle->vertex_capacity) {
        vertex_t *grown = realloc(handle->vertices, mesh->vertex_count * sizeof(vertex_t));
        if (!grown) {
            return ESP_ERR_NO_MEM;
        }
        handle->vertices = grown;
        handle->vertex_capacity = mesh->vertex_count;
    }
    vertex_t *vertices = handle->vertices;
    err = shade_vertices(mesh, o, light, vertices);
    if (err != ESP_OK) {
        return err;
    }
    const c2d_state_t *s = &handle->state;
    raster_t rs = {
        .canvas = handle, .options = o, .cull = o->cull,
        .vx = 0, .vy = 0, .vw = (float)handle->width, .vh = (float)handle->height,
        .clip_x0 = s->clip_x0, .clip_y0 = s->clip_y0, .clip_x1 = s->clip_x1, .clip_y1 = s->clip_y1,
        .fog = {o->fog_color.r, o->fog_color.g, o->fog_color.b},
        .dirty_x0 = handle->width, .dirty_y0 = handle->height,
    };
    if (o->viewport[2] > 0 && o->viewport[3] > 0) {
        if (!c2d_axis_aligned(s) || !(s->m.a > 0) || !(s->m.d > 0)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        rs.vx = c2d_map_x(s, o->viewport[0], o->viewport[1]);
        rs.vy = c2d_map_y(s, o->viewport[0], o->viewport[1]);
        rs.vw = o->viewport[2] * s->m.a;
        rs.vh = o->viewport[3] * s->m.d;
        if (!c2d_in_range(rs.vx) || !c2d_in_range(rs.vy) || !c2d_in_range(rs.vx + rs.vw) || !c2d_in_range(rs.vy + rs.vh)) {
            return ESP_OK;
        }
        rs.clip_x0 = c2d_clampi(c2d_floor(rs.vx + 0.5f), rs.clip_x0, rs.clip_x1);
        rs.clip_y0 = c2d_clampi(c2d_floor(rs.vy + 0.5f), rs.clip_y0, rs.clip_y1);
        rs.clip_x1 = c2d_clampi(c2d_floor(rs.vx + rs.vw + 0.5f), rs.clip_x0, rs.clip_x1);
        rs.clip_y1 = c2d_clampi(c2d_floor(rs.vy + rs.vh + 0.5f), rs.clip_y0, rs.clip_y1);
    }
    if (o->texture) {
        int bpp;
        (void)c2d_image_layout(o->texture, &bpp, &rs.texture_stride);
        rs.texels = o->texture->pixels;
        rs.texture_bpp = bpp;
        rs.texture_width = o->texture->width;
        rs.texture_height = o->texture->height;
    }
    for (size_t t = 0; t < triangles; ++t) {
        unsigned idx[3];
        for (int i = 0; i < 3; ++i) {
            idx[i] = mesh->indices ? mesh->indices[t * 3 + i] : (unsigned)(t * 3 + i);
        }
        unsigned c0 = outcode(&vertices[idx[0]]), c1 = outcode(&vertices[idx[1]]), c2 = outcode(&vertices[idx[2]]);
        if (c0 & c1 & c2) {
            continue;
        }
        vertex_t poly[CLIP_MAX_VERTICES] = {vertices[idx[0]], vertices[idx[1]], vertices[idx[2]]};
        if (o->lighting && !mesh->normals) {
            flat_shade(mesh, o, light, idx, poly);
        }
        int count = (c0 | c1 | c2) ? clip_polygon(poly, c0 | c1 | c2) : 3;
        for (int i = 1; i + 1 < count; ++i) {
            const vertex_t *tri[3] = {&poly[0], &poly[i], &poly[i + 1]};
            raster_triangle(&rs, tri);
        }
    }
    if (rs.dirty_x0 < rs.dirty_x1) {
        c2d_mark(handle, (float)rs.dirty_x0, (float)rs.dirty_y0, (float)rs.dirty_x1, (float)rs.dirty_y1);
    }
    if (ret_triangles) {
        *ret_triangles = rs.drawn;
    }
    return ESP_OK;
}
