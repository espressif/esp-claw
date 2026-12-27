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
/* Clipping x and y to +-GUARD * w keeps snapped coordinates small enough for exact edge functions. */
#define GUARD 4.0f
#define CLIP_PLANES 6
#define CLIP_MAX_VERTICES (3 + CLIP_PLANES)
#define DEPTH_SCALE 65535.0f
#define ALPHA_CUTOFF 128
#define MIN_W 1e-6f /* clip w at or below this cannot be projected */
#define TEX_SUBDIV 16
#define EDGE_FAST_LIMIT 32767

/* Clip-space vertex with the attributes interpolated across triangles. */
enum { V_X, V_Y, V_Z, V_W, V_R, V_G, V_B, V_U, V_V, V_FOG, V_COUNT };
/* Screen-space plane attributes; texture coordinates are divided by w for perspective correction. */
enum { A_Z, A_Q, A_S, A_T, A_R, A_G, A_B, A_FOG, A_COUNT };

typedef struct {
    float v[V_COUNT];
    uint8_t outcode;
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
    if (!(len > 1e-12f) || !isfinite(len) || !isfinite(radians)) {
        return ESP_ERR_INVALID_ARG;
    }
    float inv = 1.0f / len;
    if (!isfinite(inv)) {
        return ESP_ERR_INVALID_ARG;
    }
    x *= inv;
    y *= inv;
    z *= inv;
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

static inline float dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static inline void cross3(float out[3], const float a[3], const float b[3])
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
    float inv = 1.0f / len;
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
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

static inline void transform_point(const canvas2d_mat4_t *m, const float p[3], float out[4])
{
    const float *mm = m->m;
    float px = p[0], py = p[1], pz = p[2];
    out[0] = mm[0] * px + mm[4] * py + mm[8] * pz + mm[12];
    out[1] = mm[1] * px + mm[5] * py + mm[9] * pz + mm[13];
    out[2] = mm[2] * px + mm[6] * py + mm[10] * pz + mm[14];
    out[3] = mm[3] * px + mm[7] * py + mm[11] * pz + mm[15];
}

static inline void transform_direction(const canvas2d_mat4_t *m, const float d[3], float out[3])
{
    const float *mm = m->m;
    float dx = d[0], dy = d[1], dz = d[2];
    out[0] = mm[0] * dx + mm[4] * dy + mm[8] * dz;
    out[1] = mm[1] * dx + mm[5] * dy + mm[9] * dz;
    out[2] = mm[2] * dx + mm[6] * dy + mm[10] * dz;
}

/* Reject meshes whose object-space AABB lies completely outside any of the six frustum planes. */
static bool aabb_outside_frustum(const canvas2d_mat4_t *mvp, const float b[6])
{
    unsigned all_out = 0x3FU;
    for (int i = 0; i < 8; ++i) {
        float p[3] = {
            (i & 1) ? b[3] : b[0],
            (i & 2) ? b[4] : b[1],
            (i & 4) ? b[5] : b[2],
        };
        float c[4];
        transform_point(mvp, p, c);
        unsigned code = 0;
        if (c[2] < -c[3]) {
            code |= 1U << 0;
        }
        if (c[2] > c[3]) {
            code |= 1U << 1;
        }
        if (c[0] < -c[3]) {
            code |= 1U << 2;
        }
        if (c[0] > c[3]) {
            code |= 1U << 3;
        }
        if (c[1] < -c[3]) {
            code |= 1U << 4;
        }
        if (c[1] > c[3]) {
            code |= 1U << 5;
        }
        all_out &= code;
        if (!all_out) {
            return false;
        }
    }
    return true;
}

static inline float plane_distance(const vertex_t *p, int plane)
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

static inline uint8_t compute_outcode(const float *v)
{
    float w = v[V_W], gw = GUARD * w;
    uint8_t code = 0;
    if (v[V_Z] < -w) {
        code |= 1U << 0;
    }
    if (v[V_Z] > w) {
        code |= 1U << 1;
    }
    if (v[V_X] < -gw) {
        code |= 1U << 2;
    }
    if (v[V_X] > gw) {
        code |= 1U << 3;
    }
    if (v[V_Y] < -gw) {
        code |= 1U << 4;
    }
    if (v[V_Y] > gw) {
        code |= 1U << 5;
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
    int tex_u_mask, tex_v_mask;
    bool tex_pow2;
    bool dst_aligned_565;
    bool tex_fast_565;
    float fog[3];
    uint32_t fog_r5, fog_g6, fog_b5;
    size_t drawn;
    int dirty_x0, dirty_y0, dirty_x1, dirty_y1;
} raster_t;

static inline int64_t floor_div64(int64_t v, int64_t d)
{
    int64_t q = v / d;
    return q - (v % d != 0 && v < 0);
}

static inline int64_t ceil_div64(int64_t v, int64_t d)
{
    int64_t q = v / d;
    return q + (v % d != 0 && v > 0);
}

static inline int32_t floor_div32(int32_t v, int32_t d)
{
    int32_t q = v / d;
    return q - (v % d != 0 && v < 0);
}

static inline int32_t ceil_div32(int32_t v, int32_t d)
{
    int32_t q = v / d;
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
    int64_t dx = xb - xa, dy = yb - ya;
    int64_t center = (int64_t)y * SUBPIXEL + SUBPIXEL / 2;
    int64_t cdy = center - ya;

    /* Use 32-bit hardware division when coordinates stay inside +-EDGE_FAST_LIMIT (exact match to 64-bit formula). */
    if (dy <= EDGE_FAST_LIMIT && dx >= -EDGE_FAST_LIMIT && dx <= EDGE_FAST_LIMIT &&
            cdy >= -EDGE_FAST_LIMIT && cdy <= EDGE_FAST_LIMIT) {
        int32_t dx32 = (int32_t)dx, dy32 = (int32_t)dy;
        int32_t den = dy32 * SUBPIXEL;
        int32_t x_base = (int32_t)(xa >> SUBPIXEL_BITS);
        int32_t x_frac = (int32_t)(xa & (SUBPIXEL - 1));
        int32_t n_rel = (x_frac - SUBPIXEL / 2) * dy32 + (int32_t)cdy * dx32;
        int32_t q_rel = ceil_div32(n_rel, den);
        int32_t step_num = dx32 * SUBPIXEL;
        int32_t a = floor_div32(step_num, den);
        e->x = x_base + q_rel;
        e->rem = q_rel * den - n_rel;
        e->step = a;
        e->step_rem = step_num - a * den;
        e->den = den;
        return;
    }

    int64_t den = dy * SUBPIXEL;
    int64_t n = xa * dy + cdy * dx - (SUBPIXEL / 2) * dy;
    int64_t q = ceil_div64(n, den), step = dx * SUBPIXEL, a = floor_div64(step, den);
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

/* Clamp 16.8 fixed-point depth to [0, 0xFFFF] so near-plane rounding (z slightly < 0) never underflows. */
static inline uint32_t fixed_depth(int32_t z)
{
    if (z <= 0) {
        return 0U;
    }
    uint32_t zv = (uint32_t)z >> 8;
    return zv > 0xFFFFU ? 0xFFFFU : zv;
}

static inline uint16_t shade_texel_565(uint32_t px, bool white, uint32_t mr, uint32_t mg, uint32_t mb,
                                       uint32_t fog8, uint32_t fog_r5, uint32_t fog_g6, uint32_t fog_b5)
{
    if (fog8 >= 256U) {
        return (uint16_t)((fog_r5 << 11) | (fog_g6 << 5) | fog_b5);
    }
    uint32_t r5 = px >> 11, g6 = (px >> 5) & 63U, b5 = px & 31U;
    if (!white) {
        r5 = (r5 * mr + 128U) >> 8;
        g6 = (g6 * mg + 128U) >> 8;
        b5 = (b5 * mb + 128U) >> 8;
    }
    if (fog8) {
        uint32_t inv_fog = 256U - fog8;
        r5 = (r5 * inv_fog + fog_r5 * fog8 + 128U) >> 8;
        g6 = (g6 * inv_fog + fog_g6 * fog8 + 128U) >> 8;
        b5 = (b5 * inv_fog + fog_b5 * fog8 + 128U) >> 8;
    }
    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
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
    uint16_t flat565;
    bool flat_color;
    bool white_tint;
} planes_t;

/* Ultra-fast span for flat-shaded opaque RGB565 triangles (zero per-pixel color interpolation or RGB565 packing). */
static inline void span_flat_565(const planes_t *p, uint16_t *dst, uint16_t *zrow, int x, int y, int n)
{
    uint16_t col = p->flat565;
    if (!zrow) {
        for (int i = 0; i < n; ++i) {
            dst[i] = col;
        }
        return;
    }
    int32_t z = to_fixed(p->base[A_Z] + p->ddx[A_Z] * (float)x + p->ddy[A_Z] * (float)y, Z_SCALE);
    int32_t dz = to_fixed(p->ddx[A_Z], Z_SCALE);
    for (int i = 0; i < n; ++i) {
        uint32_t zv = fixed_depth(z);
        if (zv < zrow[i]) {
            zrow[i] = (uint16_t)zv;
            dst[i] = col;
        }
        z += dz;
    }
}

static void span_color(const planes_t *p, uint8_t *dst, uint16_t *zrow, int x, int y, int n,
                       canvas2d_format_t format, int bpp)
{
    float fx = (float)x, fy = (float)y;
    int32_t z = to_fixed(p->base[A_Z] + p->ddx[A_Z] * fx + p->ddy[A_Z] * fy, Z_SCALE), dz = to_fixed(p->ddx[A_Z], Z_SCALE);
    int32_t r = to_fixed(p->base[A_R] + p->ddx[A_R] * fx + p->ddy[A_R] * fy + 0.5f, COLOR_SCALE);
    int32_t g = to_fixed(p->base[A_G] + p->ddx[A_G] * fx + p->ddy[A_G] * fy + 0.5f, COLOR_SCALE);
    int32_t b = to_fixed(p->base[A_B] + p->ddx[A_B] * fx + p->ddy[A_B] * fy + 0.5f, COLOR_SCALE);
    int32_t dr = to_fixed(p->ddx[A_R], COLOR_SCALE), dg = to_fixed(p->ddx[A_G], COLOR_SCALE), db = to_fixed(p->ddx[A_B], COLOR_SCALE);

    /* Linear channels stay in range across the span when both ends do, so per-pixel clamps can be hoisted out. */
    bool clamp = !channel_in_range(r, dr, n) || !channel_in_range(g, dg, n) || !channel_in_range(b, db, n);
    if (!clamp) {
        for (int i = 0; i < n; ++i, dst += bpp) {
            uint32_t zv = fixed_depth(z);
            if (!zrow || zv < zrow[i]) {
                if (zrow) {
                    zrow[i] = (uint16_t)zv;
                }
                write_pixel(dst, format, (uint32_t)r >> 16, (uint32_t)g >> 16, (uint32_t)b >> 16);
            }
            z += dz;
            r += dr;
            g += dg;
            b += db;
        }
        return;
    }

    for (int i = 0; i < n; ++i, dst += bpp) {
        uint32_t zv = fixed_depth(z);
        if (!zrow || zv < zrow[i]) {
            if (zrow) {
                zrow[i] = (uint16_t)zv;
            }
            write_pixel(dst, format, (uint32_t)c2d_clampi(r >> 16, 0, 255), (uint32_t)c2d_clampi(g >> 16, 0, 255),
                        (uint32_t)c2d_clampi(b >> 16, 0, 255));
        }
        z += dz;
        r += dr;
        g += dg;
        b += db;
    }
}

/*
 * Fast RGB565->RGB565 textured span with 16-pixel perspective subdivision and fixed-point inner stepping.
 * Cuts per-pixel float division and floorf() by ~16x while stepping tint and fog smoothly per pixel in 8.8 fixed point.
 */
static void span_texture_565(const raster_t *rs, const planes_t *p, uint16_t *dst, uint16_t *zrow, int x, int y, int n)
{
    const canvas2d_mesh_options_t *opt = rs->options;
    const uint16_t *tex16 = (const uint16_t *)(const void *)rs->texels;
    const size_t pitch16 = rs->texture_stride >> 1;
    const int tw = rs->texture_width, th = rs->texture_height;
    const float ftw = (float)tw, fth = (float)th;
    const bool pow2 = rs->tex_pow2;
    const int umask = rs->tex_u_mask, vmask = rs->tex_v_mask;
    const bool has_fog = opt->fog;
    const bool white = p->white_tint;

    float fx = (float)x, fy = (float)y;
    int32_t z = to_fixed(p->base[A_Z] + p->ddx[A_Z] * fx + p->ddy[A_Z] * fy, Z_SCALE);
    int32_t dz = to_fixed(p->ddx[A_Z], Z_SCALE);

    float q = p->base[A_Q] + p->ddx[A_Q] * fx + p->ddy[A_Q] * fy;
    float s = p->base[A_S] + p->ddx[A_S] * fx + p->ddy[A_S] * fy;
    float t = p->base[A_T] + p->ddx[A_T] * fx + p->ddy[A_T] * fy;
    float dq = p->ddx[A_Q], ds = p->ddx[A_S], dt = p->ddx[A_T];

    float rf = 255.0f, gf = 255.0f, bf = 255.0f, fogf = 0.0f;
    float drf = 0.0f, dgf = 0.0f, dbf = 0.0f, dfogf = 0.0f;
    if (!white) {
        rf = p->base[A_R] + p->ddx[A_R] * fx + p->ddy[A_R] * fy;
        gf = p->base[A_G] + p->ddx[A_G] * fx + p->ddy[A_G] * fy;
        bf = p->base[A_B] + p->ddx[A_B] * fx + p->ddy[A_B] * fy;
        drf = p->ddx[A_R];
        dgf = p->ddx[A_G];
        dbf = p->ddx[A_B];
    }
    if (has_fog) {
        fogf = p->base[A_FOG] + p->ddx[A_FOG] * fx + p->ddy[A_FOG] * fy;
        dfogf = p->ddx[A_FOG];
    }

    float inv_q0 = 1.0f / q;
    float u0 = s * inv_q0, v0 = t * inv_q0;

    int i = 0;
    while (i < n) {
        int seg = n - i;
        bool last_chunk = (seg <= TEX_SUBDIV);
        if (!last_chunk) {
            seg = TEX_SUBDIV;
        }
        float fseg = (float)seg;
        float fspan = fseg - 1.0f;
        float q1, s1, t1, u1, v1, dtu, dtv, inv_step;
        if (!last_chunk) {
            q1 = q + dq * fseg;
            s1 = s + ds * fseg;
            t1 = t + dt * fseg;
            float inv_q1 = 1.0f / q1;
            u1 = s1 * inv_q1;
            v1 = t1 * inv_q1;
            dtu = (u1 - u0) * ftw;
            dtv = (v1 - v0) * fth;
            inv_step = 65536.0f / fseg;
        } else if (seg > 1) {
            /* Evaluate at the final in-span pixel so q_end stays strictly inside the clipped triangle. */
            float q_end = q + dq * fspan;
            float inv_qe = 1.0f / q_end;
            u1 = (s + ds * fspan) * inv_qe;
            v1 = (t + dt * fspan) * inv_qe;
            q1 = q_end;
            s1 = s;
            t1 = t;
            dtu = (u1 - u0) * ftw;
            dtv = (v1 - v0) * fth;
            inv_step = 65536.0f / fspan;
        } else {
            q1 = q;
            s1 = s;
            t1 = t;
            u1 = u0;
            v1 = v0;
            dtu = 0.0f;
            dtv = 0.0f;
            inv_step = 0.0f;
        }

        /* Wrap chunk origin into [0, 1) so 16.16 texel fixed point never overflows on long tiled tracks. */
        float u_base = floorf(u0), v_base = floorf(v0);
        float tu0 = (u0 - u_base) * ftw, tv0 = (v0 - v_base) * fth;

        /* Step tint and fog linearly across the chunk in 8.8 fixed point so steep gradients never band. */
        int32_t fog_fp = 0, dfog_fp = 0;
        bool chunk_fog = false;
        if (has_fog) {
            float f0 = fogf, f1 = fogf + dfogf * fspan;
            int32_t fi0 = f0 <= 0.0f ? 0 : f0 >= 1.0f ? 256 : (int32_t)(f0 * 256.0f + 0.5f);
            int32_t fi1 = (seg > 1) ? (f1 <= 0.0f ? 0 : f1 >= 1.0f ? 256 : (int32_t)(f1 * 256.0f + 0.5f)) : fi0;
            fog_fp = (fi0 << 8) + 128;
            dfog_fp = (seg > 1) ? (((fi1 - fi0) * 256) / (seg - 1)) : 0;
            chunk_fog = (fi0 | fi1) != 0;
        }
        int32_t mr_fp = 256 << 8, mg_fp = 256 << 8, mb_fp = 256 << 8;
        int32_t dmr_fp = 0, dmg_fp = 0, dmb_fp = 0;
        if (!white) {
            int32_t r0 = c2d_clampi((int)(rf * (256.0f / 255.0f) + 0.5f), 0, 256);
            int32_t g0 = c2d_clampi((int)(gf * (256.0f / 255.0f) + 0.5f), 0, 256);
            int32_t b0 = c2d_clampi((int)(bf * (256.0f / 255.0f) + 0.5f), 0, 256);
            int32_t r1 = (seg > 1) ? c2d_clampi((int)((rf + drf * fspan) * (256.0f / 255.0f) + 0.5f), 0, 256) : r0;
            int32_t g1 = (seg > 1) ? c2d_clampi((int)((gf + dgf * fspan) * (256.0f / 255.0f) + 0.5f), 0, 256) : g0;
            int32_t b1 = (seg > 1) ? c2d_clampi((int)((bf + dbf * fspan) * (256.0f / 255.0f) + 0.5f), 0, 256) : b0;
            mr_fp = (r0 << 8) + 128;
            mg_fp = (g0 << 8) + 128;
            mb_fp = (b0 << 8) + 128;
            if (seg > 1) {
                dmr_fp = ((r1 - r0) * 256) / (seg - 1);
                dmg_fp = ((g1 - g0) * 256) / (seg - 1);
                dmb_fp = ((b1 - b0) * 256) / (seg - 1);
            }
        }

        /* Tighter 8192-texel bound guarantees uf/vf never overflow int32 even at tw=8192, seg=2. */
        if (isfinite(tu0) && isfinite(tv0) && fabsf(dtu) < 8192.0f && fabsf(dtv) < 8192.0f) {
            int32_t uf = (int32_t)(tu0 * 65536.0f);
            int32_t vf = (int32_t)(tv0 * 65536.0f);
            int32_t duf = (int32_t)(dtu * inv_step);
            int32_t dvf = (int32_t)(dtv * inv_step);

            if (white && !chunk_fog && pow2) {
                /* Fastest path: pure untinted, unfogged power-of-2 RGB565 texel copy. */
                for (int k = 0; k < seg; ++k, ++i) {
                    uint32_t zv = fixed_depth(z);
                    if (!zrow || zv < zrow[i]) {
                        if (zrow) {
                            zrow[i] = (uint16_t)zv;
                        }
                        dst[i] = tex16[((vf >> 16) & vmask) * pitch16 + ((uf >> 16) & umask)];
                    }
                    z += dz;
                    uf += duf;
                    vf += dvf;
                }
            } else {
                for (int k = 0; k < seg; ++k, ++i) {
                    uint32_t zv = fixed_depth(z);
                    if (!zrow || zv < zrow[i]) {
                        int tx = uf >> 16, ty = vf >> 16;
                        if (pow2) {
                            tx &= umask;
                            ty &= vmask;
                        } else {
                            tx %= tw;
                            if (tx < 0) {
                                tx += tw;
                            }
                            ty %= th;
                            if (ty < 0) {
                                ty += th;
                            }
                        }
                        uint32_t px = tex16[(size_t)ty * pitch16 + (size_t)tx];
                        if (!white || chunk_fog) {
                            px = shade_texel_565(px, white, (uint32_t)(mr_fp >> 8), (uint32_t)(mg_fp >> 8),
                                                 (uint32_t)(mb_fp >> 8), chunk_fog ? (uint32_t)(fog_fp >> 8) : 0U,
                                                 rs->fog_r5, rs->fog_g6, rs->fog_b5);
                        }
                        dst[i] = (uint16_t)px;
                        if (zrow) {
                            zrow[i] = (uint16_t)zv;
                        }
                    }
                    z += dz;
                    uf += duf;
                    vf += dvf;
                    mr_fp += dmr_fp;
                    mg_fp += dmg_fp;
                    mb_fp += dmb_fp;
                    fog_fp += dfog_fp;
                }
            }
        } else {
            /* Extreme UV minification fallback: exact per-pixel wrap without integer overflow. */
            float qc = q, sc = s, tc = t;
            for (int k = 0; k < seg; ++k, ++i) {
                uint32_t zv = fixed_depth(z);
                if (!zrow || zv < zrow[i]) {
                    float w = 1.0f / qc;
                    int tx = texel_index(sc * w, tw), ty = texel_index(tc * w, th);
                    uint32_t px = tex16[(size_t)ty * pitch16 + (size_t)tx];
                    if (!white || chunk_fog) {
                        px = shade_texel_565(px, white, (uint32_t)(mr_fp >> 8), (uint32_t)(mg_fp >> 8),
                                             (uint32_t)(mb_fp >> 8), chunk_fog ? (uint32_t)(fog_fp >> 8) : 0U,
                                             rs->fog_r5, rs->fog_g6, rs->fog_b5);
                    }
                    dst[i] = (uint16_t)px;
                    if (zrow) {
                        zrow[i] = (uint16_t)zv;
                    }
                }
                z += dz;
                qc += dq;
                sc += ds;
                tc += dt;
                mr_fp += dmr_fp;
                mg_fp += dmg_fp;
                mb_fp += dmb_fp;
                fog_fp += dfog_fp;
            }
        }

        q = q1;
        s = s1;
        t = t1;
        u0 = u1;
        v0 = v1;
        if (!white) {
            rf += drf * fseg;
            gf += dgf * fseg;
            bf += dbf * fseg;
        }
        if (has_fog) {
            fogf += dfogf * fseg;
        }
    }
}

static void span_texture_generic(const raster_t *rs, const planes_t *p, uint8_t *dst, uint16_t *zrow, int x, int y,
                                 int n, canvas2d_format_t format, int bpp)
{
    const canvas2d_mesh_options_t *opt = rs->options;
    bool has_alpha = opt->texture->format == CANVAS2D_IMAGE_ARGB8888 || opt->texture->format == CANVAS2D_IMAGE_RGBA8888;
    /* A_FOG is last in the attribute enum and only populated when fog is enabled. */
    const int attr_count = opt->fog ? A_COUNT : A_FOG;
    float a[A_COUNT];
    for (int k = 0; k < attr_count; ++k) {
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
            if (!has_alpha || t.a >= ALPHA_CUTOFF) {
                float unpremul = has_alpha ? 1.0f / (float)t.a : 1.0f / 255.0f;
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
        for (int k = 0; k < attr_count; ++k) {
            a[k] += p->ddx[k];
        }
    }
}

static C2D_HOT_O2 void raster_span(raster_t *rs, const planes_t *p, int y, int x0, int x1)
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
    bool rgb565 = c->format == CANVAS2D_FORMAT_RGB565;

    if (rs->options->texture) {
        if (rs->tex_fast_565) {
            span_texture_565(rs, p, (uint16_t *)(void *)dst, zrow, x0, y, n);
        } else {
            span_texture_generic(rs, p, dst, zrow, x0, y, n, c->format, c->bpp);
        }
    } else if (rgb565 && p->flat_color && rs->dst_aligned_565) {
        span_flat_565(p, (uint16_t *)(void *)dst, zrow, x0, y, n);
    } else {
        span_color(p, dst, zrow, x0, y, n, c->format, c->bpp);
    }

    rs->dirty_x0 = x0 < rs->dirty_x0 ? x0 : rs->dirty_x0;
    rs->dirty_x1 = x1 > rs->dirty_x1 ? x1 : rs->dirty_x1;
    rs->dirty_y0 = y < rs->dirty_y0 ? y : rs->dirty_y0;
    rs->dirty_y1 = y + 1 > rs->dirty_y1 ? y + 1 : rs->dirty_y1;
}

static inline void compute_plane(planes_t *p, int k, float a0, float a1, float a2,
                                 float fx0, float fy0, float dx1, float dy1, float dx2, float dy2, float inv_area)
{
    float d1 = a1 - a0, d2 = a2 - a0;
    float ddx = (d1 * dy2 - d2 * dy1) * inv_area;
    float ddy = (d2 * dx1 - d1 * dx2) * inv_area;
    p->ddx[k] = ddx;
    p->ddy[k] = ddy;
    p->base[k] = a0 + ddx * (0.5f - fx0) + ddy * (0.5f - fy0);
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
    bool textured = rs->options->texture != NULL;
    bool premix_fog = rs->options->fog && !textured;
    for (int i = 0; i < 3; ++i) {
        const float *v = tri[i]->v;
        float q = 1.0f / v[V_W];
        X[i] = c2d_floor((rs->vx + (v[V_X] * q * 0.5f + 0.5f) * rs->vw) * SUBPIXEL + 0.5f);
        Y[i] = c2d_floor((rs->vy + (0.5f - v[V_Y] * q * 0.5f) * rs->vh) * SUBPIXEL + 0.5f);
        attr[i][A_Z] = v[V_Z] * q * 0.5f + 0.5f;
        if (textured) {
            attr[i][A_Q] = q;
            attr[i][A_S] = v[V_U] * q;
            attr[i][A_T] = v[V_V] * q;
        }
        if (rs->options->fog) {
            attr[i][A_FOG] = c2d_maxf(0.0f, c2d_minf(1.0f, v[V_FOG]));
        } else {
            attr[i][A_FOG] = 0.0f;
        }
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
    /* First rows whose pixel centers lie at or below each vertex (exact power-of-2 ceil division). */
    int y_top = (int)((Y[top] + SUBPIXEL / 2 - 1) >> SUBPIXEL_BITS);
    int y_mid = (int)((Y[mid] + SUBPIXEL / 2 - 1) >> SUBPIXEL_BITS);
    int y_bottom = (int)((Y[bottom] + SUBPIXEL / 2 - 1) >> SUBPIXEL_BITS);
    int y = y_top > rs->clip_y0 ? y_top : rs->clip_y0, y_end = y_bottom < rs->clip_y1 ? y_bottom : rs->clip_y1;
    if (y >= y_end) {
        return;
    }

    planes_t p;
    float fx0 = (float)X[0] * (1.0f / SUBPIXEL), fy0 = (float)Y[0] * (1.0f / SUBPIXEL);
    float dx1 = (float)(X[1] - X[0]) * (1.0f / SUBPIXEL), dy1 = (float)(Y[1] - Y[0]) * (1.0f / SUBPIXEL);
    float dx2 = (float)(X[2] - X[0]) * (1.0f / SUBPIXEL), dy2 = (float)(Y[2] - Y[0]) * (1.0f / SUBPIXEL);
    float inv_area = 1.0f / (dx1 * dy2 - dx2 * dy1);

    /* Only compute plane equations for attributes actually used by the active span shader. */
    compute_plane(&p, A_Z, attr[0][A_Z], attr[1][A_Z], attr[2][A_Z], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);

    if (!textured) {
        float dr1 = fabsf(attr[1][A_R] - attr[0][A_R]) + fabsf(attr[2][A_R] - attr[0][A_R]);
        float dg1 = fabsf(attr[1][A_G] - attr[0][A_G]) + fabsf(attr[2][A_G] - attr[0][A_G]);
        float db1 = fabsf(attr[1][A_B] - attr[0][A_B]) + fabsf(attr[2][A_B] - attr[0][A_B]);
        p.flat_color = (dr1 + dg1 + db1) < 0.02f;
        if (p.flat_color && rs->dst_aligned_565) {
            uint32_t r = (uint32_t)c2d_clampi((int)(attr[0][A_R] + 0.5f), 0, 255);
            uint32_t g = (uint32_t)c2d_clampi((int)(attr[0][A_G] + 0.5f), 0, 255);
            uint32_t b = (uint32_t)c2d_clampi((int)(attr[0][A_B] + 0.5f), 0, 255);
            p.flat565 = c2d_pack565(r, g, b);
        } else {
            p.flat_color = false;
            compute_plane(&p, A_R, attr[0][A_R], attr[1][A_R], attr[2][A_R], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
            compute_plane(&p, A_G, attr[0][A_G], attr[1][A_G], attr[2][A_G], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
            compute_plane(&p, A_B, attr[0][A_B], attr[1][A_B], attr[2][A_B], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
        }
    } else {
        p.flat_color = false;
        compute_plane(&p, A_Q, attr[0][A_Q], attr[1][A_Q], attr[2][A_Q], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
        compute_plane(&p, A_S, attr[0][A_S], attr[1][A_S], attr[2][A_S], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
        compute_plane(&p, A_T, attr[0][A_T], attr[1][A_T], attr[2][A_T], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
        p.white_tint = rs->tex_fast_565 &&
                       attr[0][A_R] >= 254.5f && attr[1][A_R] >= 254.5f && attr[2][A_R] >= 254.5f &&
                       attr[0][A_G] >= 254.5f && attr[1][A_G] >= 254.5f && attr[2][A_G] >= 254.5f &&
                       attr[0][A_B] >= 254.5f && attr[1][A_B] >= 254.5f && attr[2][A_B] >= 254.5f;
        if (!p.white_tint) {
            compute_plane(&p, A_R, attr[0][A_R], attr[1][A_R], attr[2][A_R], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
            compute_plane(&p, A_G, attr[0][A_G], attr[1][A_G], attr[2][A_G], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
            compute_plane(&p, A_B, attr[0][A_B], attr[1][A_B], attr[2][A_B], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
        }
        if (rs->options->fog) {
            compute_plane(&p, A_FOG, attr[0][A_FOG], attr[1][A_FOG], attr[2][A_FOG], fx0, fy0, dx1, dy1, dx2, dy2, inv_area);
        }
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
    if (mesh->indices && mesh->index_count && !mesh->vertex_count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!mesh->prevalidated) {
        for (size_t i = 0; mesh->indices && i < mesh->index_count; ++i) {
            if (mesh->indices[i] >= mesh->vertex_count) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    if (mesh->bounds) {
        for (int i = 0; i < 6; ++i) {
            if (!isfinite(mesh->bounds[i])) {
                return ESP_ERR_INVALID_ARG;
            }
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

/* True when the upper-left 3x3 of m is a uniform-scale orthogonal transform (rigid + uniform scale). */
static bool model_is_uniform_ortho(const canvas2d_mat4_t *m)
{
    const float *mm = m->m;
    const float c0[3] = {mm[0], mm[1], mm[2]};
    const float c1[3] = {mm[4], mm[5], mm[6]};
    const float c2[3] = {mm[8], mm[9], mm[10]};
    float l0 = dot3(c0, c0), l1 = dot3(c1, c1), l2 = dot3(c2, c2);
    if (!(l0 > 1e-12f) || !isfinite(l0) || !isfinite(l1) || !isfinite(l2)) {
        return false;
    }
    float tol = l0 * 1e-4f;
    return fabsf(l1 - l0) <= tol && fabsf(l2 - l0) <= tol &&
           fabsf(dot3(c0, c1)) <= tol && fabsf(dot3(c0, c2)) <= tol && fabsf(dot3(c1, c2)) <= tol;
}

/* Transform every vertex once into clip space with its lit color, UVs, fog factor, and clip outcode. */
static esp_err_t shade_vertices(const canvas2d_mesh_t *mesh, const canvas2d_mesh_options_t *o,
                                const canvas2d_mat4_t *mvp, const float light[3], vertex_t *out)
{
    const bool prevalid = mesh->prevalidated;
    const bool lit_smooth = o->lighting && mesh->normals != NULL;
    const bool has_fog = o->fog;
    const bool has_uv = mesh->uvs != NULL;
    const canvas2d_color_t *colors = mesh->colors;

    /* Pre-transform directional light into object space when model 3x3 is orthogonal with uniform scale. */
    float obj_light[3] = {0.0f, 0.0f, 0.0f};
    const bool fast_light = lit_smooth && prevalid && model_is_uniform_ortho(&o->model);
    if (fast_light) {
        const float *mm = o->model.m;
        obj_light[0] = mm[0] * light[0] + mm[1] * light[1] + mm[2] * light[2];
        obj_light[1] = mm[4] * light[0] + mm[5] * light[1] + mm[6] * light[2];
        obj_light[2] = mm[8] * light[0] + mm[9] * light[1] + mm[10] * light[2];
        if (!normalize3(obj_light)) {
            obj_light[0] = obj_light[1] = obj_light[2] = 0.0f;
        }
    }

    const float inv255 = 1.0f / 255.0f;
    const float base_r = (float)o->color.r * inv255;
    const float base_g = (float)o->color.g * inv255;
    const float base_b = (float)o->color.b * inv255;
    const float amb_r = (float)o->ambient.r * inv255, amb_g = (float)o->ambient.g * inv255, amb_b = (float)o->ambient.b * inv255;
    const float lgt_r = (float)o->light_color.r * inv255, lgt_g = (float)o->light_color.g * inv255, lgt_b = (float)o->light_color.b * inv255;
    const float inv_fog = has_fog ? 1.0f / (o->fog_far - o->fog_near) : 0.0f;
    const float fog_near = o->fog_near;

    for (size_t i = 0; i < mesh->vertex_count; ++i) {
        const float *p = mesh->positions + i * 3;
        float *v = out[i].v;
        if (!prevalid && (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]))) {
            return ESP_ERR_INVALID_ARG;
        }
        transform_point(mvp, p, v);
        out[i].outcode = compute_outcode(v);

        float cr = colors ? base_r * (float)colors[i].r : (float)o->color.r;
        float cg = colors ? base_g * (float)colors[i].g : (float)o->color.g;
        float cb = colors ? base_b * (float)colors[i].b : (float)o->color.b;
        if (lit_smooth) {
            float ndotl;
            if (fast_light) {
                ndotl = c2d_maxf(0.0f, dot3(mesh->normals + i * 3, obj_light));
            } else {
                float n[3];
                transform_direction(&o->model, mesh->normals + i * 3, n);
                ndotl = normalize3(n) ? c2d_maxf(0.0f, dot3(n, light)) : 0.0f;
            }
            cr *= (amb_r + lgt_r * ndotl);
            cg *= (amb_g + lgt_g * ndotl);
            cb *= (amb_b + lgt_b * ndotl);
        }
        v[V_R] = cr;
        v[V_G] = cg;
        v[V_B] = cb;
        if (has_uv) {
            float u = mesh->uvs[i * 2], vv = mesh->uvs[i * 2 + 1];
            if (!prevalid && !(u >= -CANVAS2D_MESH_UV_LIMIT && u <= CANVAS2D_MESH_UV_LIMIT &&
                               vv >= -CANVAS2D_MESH_UV_LIMIT && vv <= CANVAS2D_MESH_UV_LIMIT)) {
                return ESP_ERR_INVALID_ARG;
            }
            v[V_U] = u;
            v[V_V] = vv;
        } else {
            v[V_U] = 0.0f;
            v[V_V] = 0.0f;
        }
        v[V_FOG] = has_fog ? (v[V_W] - fog_near) * inv_fog : 0.0f;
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
    float inv255 = 1.0f / 255.0f;
    float shade[3] = {
        (o->ambient.r + o->light_color.r * ndotl) * inv255,
        (o->ambient.g + o->light_color.g * ndotl) * inv255,
        (o->ambient.b + o->light_color.b * ndotl) * inv255,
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

    const c2d_state_t *s = &handle->state;
    const bool dst_aligned_565 = (handle->format == CANVAS2D_FORMAT_RGB565) &&
                                 ((((uintptr_t)handle->pixels | handle->stride) & 1U) == 0);
    raster_t rs = {
        .canvas = handle, .options = o, .cull = o->cull,
        .vx = 0, .vy = 0, .vw = (float)handle->width, .vh = (float)handle->height,
        .clip_x0 = s->clip_x0, .clip_y0 = s->clip_y0, .clip_x1 = s->clip_x1, .clip_y1 = s->clip_y1,
        .dst_aligned_565 = dst_aligned_565,
        .fog = {o->fog_color.r, o->fog_color.g, o->fog_color.b},
        .dirty_x0 = handle->width, .dirty_y0 = handle->height,
    };
    rs.fog_r5 = o->fog_color.r >> 3;
    rs.fog_g6 = o->fog_color.g >> 2;
    rs.fog_b5 = o->fog_color.b >> 3;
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

    canvas2d_mat4_t mvp;
    canvas2d_mat4_multiply(&mvp, &o->view_projection, &o->model);

    /* Fast mesh-level AABB frustum reject skips vertex buffer growth and transforms for off-screen meshes. */
    if (mesh->bounds && aabb_outside_frustum(&mvp, mesh->bounds)) {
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
    err = shade_vertices(mesh, o, &mvp, light, vertices);
    if (err != ESP_OK) {
        return err;
    }
    if (o->texture) {
        int bpp;
        (void)c2d_image_layout(o->texture, &bpp, &rs.texture_stride);
        rs.texels = o->texture->pixels;
        rs.texture_bpp = bpp;
        rs.texture_width = o->texture->width;
        rs.texture_height = o->texture->height;
        rs.tex_pow2 = (rs.texture_width > 0 && (rs.texture_width & (rs.texture_width - 1)) == 0) &&
                      (rs.texture_height > 0 && (rs.texture_height & (rs.texture_height - 1)) == 0);
        rs.tex_u_mask = rs.texture_width - 1;
        rs.tex_v_mask = rs.texture_height - 1;
        rs.tex_fast_565 = rs.dst_aligned_565 &&
                          (o->texture->format == CANVAS2D_IMAGE_RGB565) &&
                          rs.texture_width <= 8192 && rs.texture_height <= 8192 &&
                          (((uintptr_t)rs.texels | rs.texture_stride) & 1U) == 0;
    }

    const uint16_t *indices = mesh->indices;
    const bool flat_lit = o->lighting && !mesh->normals;
    for (size_t t = 0; t < triangles; ++t) {
        unsigned i0 = indices ? indices[t * 3]     : (unsigned)(t * 3);
        unsigned i1 = indices ? indices[t * 3 + 1] : (unsigned)(t * 3 + 1);
        unsigned i2 = indices ? indices[t * 3 + 2] : (unsigned)(t * 3 + 2);
        unsigned c0 = vertices[i0].outcode, c1 = vertices[i1].outcode, c2 = vertices[i2].outcode;
        if (c0 & c1 & c2) {
            continue;
        }
        unsigned any_out = c0 | c1 | c2;
        if (!any_out && !flat_lit) {
            const vertex_t *tri[3] = {&vertices[i0], &vertices[i1], &vertices[i2]};
            raster_triangle(&rs, tri);
            continue;
        }
        vertex_t poly[CLIP_MAX_VERTICES] = {vertices[i0], vertices[i1], vertices[i2]};
        if (flat_lit) {
            unsigned idx[3] = {i0, i1, i2};
            flat_shade(mesh, o, light, idx, poly);
        }
        int count = any_out ? clip_polygon(poly, any_out) : 3;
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
