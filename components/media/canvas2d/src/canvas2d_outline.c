/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

#include "canvas2d_path.h"

#define CURVE_MAX_SEGMENTS 64

void c2d_outline_begin(c2d_outline_t *o, canvas2d_handle_t c)
{
    *o = (c2d_outline_t) {
        .canvas = c, .stretch = c2d_stretch(&c->state), .err = ESP_OK,
    };
    c2d_raster_reset(c);
}

static bool to_device(c2d_outline_t *o, float x, float y, float *dx, float *dy)
{
    const c2d_state_t *s = &o->canvas->state;
    *dx = c2d_map_x(s, x, y);
    *dy = c2d_map_y(s, x, y);
    if (!c2d_in_range(*dx) || !c2d_in_range(*dy)) {
        o->outside = true;
    }
    return !o->outside && o->err == ESP_OK;
}

static void edge_to(c2d_outline_t *o, float x, float y)
{
    if (o->err == ESP_OK && !o->outside) {
        o->err = c2d_raster_edge(o->canvas, o->px, o->py, x, y);
    }
    o->px = x;
    o->py = y;
}

void c2d_outline_close(c2d_outline_t *o)
{
    if (o->open) {
        edge_to(o, o->sx, o->sy);
        o->open = false;
    }
}

void c2d_outline_move_to(c2d_outline_t *o, float x, float y)
{
    c2d_outline_close(o);
    o->ux = x;
    o->uy = y;
    float dx, dy;
    if (to_device(o, x, y, &dx, &dy)) {
        o->sx = o->px = dx;
        o->sy = o->py = dy;
        o->open = true;
    }
}

void c2d_outline_line_to(c2d_outline_t *o, float x, float y)
{
    o->ux = x;
    o->uy = y;
    float dx, dy;
    if (o->open && to_device(o, x, y, &dx, &dy)) {
        edge_to(o, dx, dy);
    }
}

/* Uniform steps that keep a curve with the given user-space chord deviation within the device tolerance. */
static int curve_segments(const c2d_outline_t *o, float deviation)
{
    float n = ceilf(sqrtf(deviation * o->stretch / CANVAS2D_PATH_TOLERANCE));
    return n < 1 ? 1 : n > CURVE_MAX_SEGMENTS ? CURVE_MAX_SEGMENTS : (int)n;
}

void c2d_outline_quad_to(c2d_outline_t *o, float cx, float cy, float x, float y)
{
    float x0 = o->ux, y0 = o->uy, ddx = x0 - 2 * cx + x, ddy = y0 - 2 * cy + y;
    /* Chord error of n uniform steps is |P0 - 2P1 + P2| / (4 n^2). */
    int n = curve_segments(o, sqrtf(ddx * ddx + ddy * ddy) * 0.25f);
    for (int i = 1; i <= n; ++i) {
        float t = (float)i / n, u = 1.0f - t;
        c2d_outline_line_to(o, u * u * x0 + 2 * u * t * cx + t * t * x, u * u * y0 + 2 * u * t * cy + t * t * y);
    }
}

void c2d_outline_cubic_to(c2d_outline_t *o, float c1x, float c1y, float c2x, float c2y, float x, float y)
{
    float x0 = o->ux, y0 = o->uy;
    float ax = x0 - 2 * c1x + c2x, ay = y0 - 2 * c1y + c2y, bx = c1x - 2 * c2x + x, by = c1y - 2 * c2y + y;
    /* Chord error of n uniform steps is at most 3 m / (4 n^2). */
    int n = curve_segments(o, c2d_maxf(sqrtf(ax * ax + ay * ay), sqrtf(bx * bx + by * by)) * 0.75f);
    for (int i = 1; i <= n; ++i) {
        float t = (float)i / n, u = 1.0f - t;
        float w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
        c2d_outline_line_to(o, w0 * x0 + w1 * c1x + w2 * c2x + w3 * x, w0 * y0 + w1 * c1y + w2 * c2y + w3 * y);
    }
}

void c2d_outline_arc(c2d_outline_t *o, float cx, float cy, float radius, float a0, float sweep)
{
    int n = c2d_arc_segments(radius * o->stretch, sweep, C2D_ARC_MAX_SEGMENTS);
    float x = cx + radius * cosf(a0), y = cy + radius * sinf(a0);
    if (o->open) {
        c2d_outline_line_to(o, x, y);
    } else {
        c2d_outline_move_to(o, x, y);
    }
    for (int i = 1; i <= n; ++i) {
        float a = a0 + sweep * ((float)i / n);
        c2d_outline_line_to(o, cx + radius * cosf(a), cy + radius * sinf(a));
    }
}

void c2d_outline_polygon(c2d_outline_t *o, const float *xy, int n)
{
    float area2 = 0;
    for (int k = 0; k < n; ++k) {
        const float *a = xy + k * 2, *p = xy + ((k + 1) % n) * 2;
        area2 += a[0] * p[1] - p[0] * a[1];
    }
    for (int k = 0; k < n; ++k) {
        int i = area2 >= 0 ? k : n - 1 - k;
        if (k == 0) {
            c2d_outline_move_to(o, xy[i * 2], xy[i * 2 + 1]);
        } else {
            c2d_outline_line_to(o, xy[i * 2], xy[i * 2 + 1]);
        }
    }
    c2d_outline_close(o);
}

esp_err_t c2d_outline_fill(c2d_outline_t *o, const c2d_blitter_t *b)
{
    c2d_outline_close(o);
    if (o->err == ESP_OK && !o->outside) {
        c2d_raster_fill(o->canvas, b);
    }
    return o->err;
}
