/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lobster_raster.h"

#include <math.h>
#include <string.h>

#define VERTICAL_SAMPLES 4
#define SAMPLE_COVERAGE 256

typedef uint32_t __attribute__((may_alias)) pixel_pair_t;

static void solid_pixels(uint16_t *pixels, size_t count, uint16_t color)
{
    if (count && ((uintptr_t)pixels & 3U)) {
        *pixels++ = color;
        --count;
    }
    pixel_pair_t *pairs = (pixel_pair_t *)pixels;
    uint32_t packed = (uint32_t)color | ((uint32_t)color << 16);
    while (count >= 16) {
        pairs[0] = packed; pairs[1] = packed; pairs[2] = packed; pairs[3] = packed;
        pairs[4] = packed; pairs[5] = packed; pairs[6] = packed; pairs[7] = packed;
        pairs += 8; count -= 16;
    }
    while (count >= 2) {
        *pairs++ = packed;
        count -= 2;
    }
    if (count) {
        *(uint16_t *)pairs = color;
    }
}

void lobster_raster_clear(lobster_raster_t *r, uint16_t color)
{
    solid_pixels(r->pixels, (size_t)r->width * r->height, color);
}

uint16_t lobster_rgb(unsigned r, unsigned g, unsigned b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void blend(uint16_t *pixel, uint8_t *mask, uint16_t fg, unsigned alpha)
{
    // RGB565A8 stores straight color. Only translucent overlaps need normalization.
    if (mask && *mask != UINT8_MAX) {
        unsigned behind = (*mask * (256U - alpha) + 128U) >> 8;
        unsigned combined = alpha + behind;
        *mask = combined >= UINT8_MAX ? UINT8_MAX : combined;
        if (!behind) {
            *pixel = fg;
            return;
        }
        alpha = (alpha << 8) / combined;
    }
    uint16_t bg = *pixel;
    unsigned inv = 256U - alpha;
    unsigned r = ((((bg >> 11) & 31U) * inv + ((fg >> 11) & 31U) * alpha) >> 8);
    unsigned g = ((((bg >> 5) & 63U) * inv + ((fg >> 5) & 63U) * alpha) >> 8);
    unsigned b = (((bg & 31U) * inv + (fg & 31U) * alpha) >> 8);
    *pixel = (uint16_t)((r << 11) | (g << 5) | b);
}

lobster_matrix_t lobster_matrix(float x, float y, float angle, float dx, float dy,
                                float sx, float sy)
{
    const float radians = angle * 0.01745329252f;
    const float c = cosf(radians), s = sinf(radians);
    lobster_matrix_t m = {c * sx, -s * sy, s * sx, c * sy, 0, 0};
    m.tx = x + dx - m.a * x - m.b * y;
    m.ty = y + dy - m.c * x - m.d * y;
    return m;
}

lobster_matrix_t lobster_compose(lobster_matrix_t p, lobster_matrix_t q)
{
    return (lobster_matrix_t) {
        p.a * q.a + p.b * q.c, p.a * q.b + p.b * q.d,
            p.c * q.a + p.d * q.c, p.c * q.b + p.d * q.d,
            p.a * q.tx + p.b * q.ty + p.tx,
            p.c * q.tx + p.d * q.ty + p.ty,
    };
}

static lobster_point_t apply(lobster_matrix_t m, float x, float y)
{
    return (lobster_point_t) {
        m.a * x + m.b * y + m.tx, m.c * x + m.d * y + m.ty
    };
}

void lobster_raster_attachment(lobster_raster_t *r, lobster_matrix_t m, const uint8_t *rgba)
{
    // Inverse sampling avoids holes when the head tilts or stretches.
    const float det = m.a * m.d - m.b * m.c;
    if (det == 0) {
        return;
    }
    const float w = LOBSTER_ATTACHMENT_WIDTH / 2.0f, h = LOBSTER_ATTACHMENT_HEIGHT / 2.0f;
    lobster_point_t center = apply(m, w, h);
    float dx = fabsf(m.a) * w + fabsf(m.b) * h;
    float dy = fabsf(m.c) * w + fabsf(m.d) * h;
    int left = fmaxf(0, center.x - dx), right = fminf(r->width, ceilf(center.x + dx));
    int top = fmaxf(0, center.y - dy), bottom = fminf(r->height, ceilf(center.y + dy));
    float du = m.d / det, dv = -m.c / det;
    for (int y = top; y < bottom; ++y) {
        float u = du * (left + 0.5f - m.tx) - m.b / det * (y + 0.5f - m.ty);
        float v = dv * (left + 0.5f - m.tx) + m.a / det * (y + 0.5f - m.ty);
        for (int x = left; x < right; ++x, u += du, v += dv) {
            if (u < 0 || v < 0 || u >= LOBSTER_ATTACHMENT_WIDTH || v >= LOBSTER_ATTACHMENT_HEIGHT) {
                continue;
            }
            const uint8_t *src = rgba + ((unsigned)v * LOBSTER_ATTACHMENT_WIDTH + (unsigned)u) * LOBSTER_ATTACHMENT_CHANNELS;
            if (src[3]) {
                size_t index = y * r->width + x;
                uint16_t color = lobster_rgb(src[0], src[1], src[2]);
                blend(&r->pixels[index], r->alpha ? &r->alpha[index] : NULL, color, src[3] == 255 ? 256 : src[3]);
            }
        }
    }
}

static inline void coverage_delta(lobster_raster_t *r, int x, int amount)
{
    if (!amount) {
        return;
    }
    r->events[(unsigned)x >> 5] |= 1U << ((unsigned)x & 31U);
    r->coverage[x] += amount;
}

static void color_run(uint16_t *row, uint8_t *mask, int x, int end, int coverage,
                      uint16_t color, unsigned opacity)
{
    if (!coverage || end <= x) {
        return;
    }
    unsigned alpha = ((unsigned)coverage * opacity) / (VERTICAL_SAMPLES * SAMPLE_COVERAGE);
    if (alpha >= 256U) {
        solid_pixels(row + x, end - x, color);
        if (mask) {
            memset(mask + x, UINT8_MAX, end - x);
        }
    } else if (alpha) {
        for (; x < end; ++x) {
            blend(&row[x], mask ? &mask[x] : NULL, color, alpha);
        }
    }
}

static void coverage_span(lobster_raster_t *r, float a, float b)
{
    if (a < 0) {
        a = 0;
    }
    if (b > r->width) {
        b = (float)r->width;
    }
    if (b <= a) {
        return;
    }
    int first = (int)floorf(a), last = (int)ceilf(b) - 1;
    if (first == last) {
        int amount = (int)((b - a) * SAMPLE_COVERAGE);
        coverage_delta(r, first, amount);
        coverage_delta(r, first + 1, -amount);
        return;
    }
    int left = (int)((first + 1 - a) * SAMPLE_COVERAGE);
    int right = (int)((b - last) * SAMPLE_COVERAGE);
    /* Difference spans: four AA samples touch only their boundary pixels.
     * One prefix sum emits each interior pixel once, rather than four times. */
    coverage_delta(r, first, left);
    coverage_delta(r, first + 1, SAMPLE_COVERAGE - left);
    coverage_delta(r, last, right - SAMPLE_COVERAGE);
    coverage_delta(r, last + 1, -right);
}

static void fill(lobster_raster_t *r, const lobster_point_t *points, size_t n,
                 uint16_t color, unsigned opacity)
{
    float lo = (float)r->height, hi = 0;
    int xmin = (int)r->width, xmax = 0;
    for (size_t i = 0; i < n; ++i) {
        if (points[i].y < lo) {
            lo = points[i].y;
        }
        if (points[i].y > hi) {
            hi = points[i].y;
        }
        if (points[i].x < xmin) {
            xmin = (int)floorf(points[i].x);
        }
        if (points[i].x > xmax) {
            xmax = (int)ceilf(points[i].x);
        }
    }
    int y0 = (int)floorf(lo), y1 = (int)ceilf(hi);
    if (y0 < 0) {
        y0 = 0;
    }
    if (y1 > (int)r->height) {
        y1 = (int)r->height;
    }
    if (xmin < 0) {
        xmin = 0;
    }
    if (xmax > (int)r->width) {
        xmax = (int)r->width;
    }
    if (xmax <= xmin) {
        return;
    }
    size_t edge_count = 0;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        lobster_point_t a = points[j], b = points[i];
        if (fabsf(a.y - b.y) < 0.000001f) {
            continue;
        }
        if (a.y > b.y) {
            lobster_point_t swap = a;
            a = b;
            b = swap;
        }
        size_t index = edge_count++;
        r->edges[index] = (lobster_edge_t) {
            a.y, b.y, a.x, (b.x - a.x) / (b.y - a.y)
        };
        size_t k = index;
        while (k && r->edges[r->order[k - 1]].ymin > a.y) {
            r->order[k] = r->order[k - 1];
            --k;
        }
        r->order[k] = index;
    }
    size_t next_edge = 0, active_count = 0;
    for (int y = y0; y < y1; ++y) {
        memset(r->coverage + xmin, 0, (size_t)(xmax - xmin + 1) * sizeof(r->coverage[0]));
        memset(r->events + xmin / 32, 0, (size_t)(xmax / 32 - xmin / 32 + 1) * sizeof(r->events[0]));
        for (int sample = 0; sample < VERTICAL_SAMPLES; ++sample) {
            float scan = y + (sample + 0.5f) / VERTICAL_SAMPLES;
            for (size_t k = 0; k < active_count;) {
                if (r->edges[r->active[k]].ymax <= scan) {
                    r->active[k] = r->active[--active_count];
                } else {
                    ++k;
                }
            }
            while (next_edge < edge_count && r->edges[r->order[next_edge]].ymin <= scan) {
                unsigned edge = r->order[next_edge++];
                if (r->edges[edge].ymax > scan) {
                    r->active[active_count++] = edge;
                }
            }
            size_t count = 0;
            for (size_t i = 0; i < active_count; ++i) {
                const lobster_edge_t *edge = &r->edges[r->active[i]];
                float x = edge->x + (scan - edge->ymin) * edge->slope;
                size_t k = count++;
                while (k && r->crossings[k - 1] > x) {
                    r->crossings[k] = r->crossings[k - 1];
                    --k;
                }
                r->crossings[k] = x;
            }
            for (size_t i = 0; i + 1 < count; i += 2) {
                coverage_span(r, r->crossings[i], r->crossings[i + 1]);
            }
        }
        uint16_t *row = r->pixels + (size_t)y * r->width;
        uint8_t *mask = r->alpha ? r->alpha + (size_t)y * r->width : NULL;
        int coverage = 0;
        int previous = xmin;
        /* A compact bit set orders coverage changes without insertion sorting.
         * Every opaque interior is emitted as one constant-color run. */
        for (int word = xmin / 32; word <= xmax / 32; ++word) {
            uint32_t bits = r->events[word];
            while (bits) {
                int x = word * 32 + __builtin_ctz(bits);
                color_run(row, mask, previous, x, coverage, color, opacity);
                coverage += r->coverage[x];
                previous = x;
                bits &= bits - 1;
            }
        }
        color_run(row, mask, previous, xmax, coverage, color, opacity);
    }
}

static void offset(lobster_raster_t *r, size_t n, float distance)
{
    float area = 0;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        area += r->points[j].x * r->points[i].y - r->points[i].x * r->points[j].y;
    }
    if (area < 0) {
        distance = -distance;
    }
    for (size_t i = 0; i < n; ++i) {
        lobster_point_t before = r->points[(i + n - 1) % n];
        lobster_point_t here = r->points[i], after = r->points[(i + 1) % n];
        float ax = here.x - before.x, ay = here.y - before.y;
        float bx = after.x - here.x, by = after.y - here.y;
        float al = sqrtf(ax * ax + ay * ay), bl = sqrtf(bx * bx + by * by);
        if (al < 0.0001f || bl < 0.0001f) {
            r->expanded[i] = here;
            continue;
        }
        float nx = ay / al + by / bl, ny = -ax / al - bx / bl;
        float denominator = nx * (by / bl) + ny * (-bx / bl);
        float factor = fabsf(denominator) > 0.1f ? distance / denominator : 0;
        float limit = fabsf(distance) * 2.5f;
        float length = sqrtf(nx * nx + ny * ny);
        if (length > 0 && fabsf(factor) * length > limit) {
            factor = copysignf(limit / length, factor);
        }
        r->expanded[i] = (lobster_point_t) {
            here.x + nx * factor, here.y + ny * factor
        };
    }
}

static void shape(lobster_raster_t *r, size_t n, uint16_t color, uint16_t stroke,
                  float line_width, unsigned opacity)
{
    if (line_width > 0) {
        offset(r, n, line_width * 0.5f);
        fill(r, r->expanded, n, stroke, opacity);
        offset(r, n, -line_width * 0.5f);
        fill(r, r->expanded, n, color, opacity);
    } else {
        fill(r, r->points, n, color, opacity);
    }
}

void lobster_raster_mesh(lobster_raster_t *r, const lobster_mesh_t *mesh,
                         lobster_matrix_t matrix, uint16_t color, uint16_t stroke,
                         float line_width, unsigned opacity)
{
    for (size_t i = 0; i < mesh->count; ++i) {
        r->points[i] = apply(matrix, mesh->xy[i * 2] * 0.25f, mesh->xy[i * 2 + 1] * 0.25f);
    }
    shape(r, mesh->count, color, stroke, line_width, opacity);
}

void lobster_raster_ellipse(lobster_raster_t *r, lobster_matrix_t matrix,
                            float x, float y, float rx, float ry, uint16_t color,
                            uint16_t stroke, float line_width, unsigned opacity)
{
    unsigned n = rx > 60 || ry > 60 ? 64 : 32;
    for (unsigned i = 0; i < n; ++i) {
        unsigned k = i * 64 / n;
        r->points[i] = apply(matrix, x + rx * lobster_unit_circle[k * 2] / 32767.0f,
                             y + ry * lobster_unit_circle[k * 2 + 1] / 32767.0f);
    }
    shape(r, n, color, stroke, line_width, opacity);
}
