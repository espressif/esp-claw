/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_path.h"

#include <stdlib.h>
#include "canvas2d_priv.h"

#define PATH_INITIAL_CAPACITY 16
#define CURVE_MAX_SEGMENTS 128
#define JOIN_MAX_SEGMENTS 32
#define CAP_SEGMENTS 16
#define EPSILON 1e-6f

enum {
    POINT_START = 1 << 0, /* first point of a contour */
    POINT_CLOSE = 1 << 1, /* last point of a closed contour */
};

typedef struct {
    float x, y;
    uint8_t flags;
} path_point_t;

struct canvas2d_path_t {
    canvas2d_alloc_fn_t alloc;
    void *alloc_ctx;
    path_point_t *points;
    size_t count, capacity;
    size_t contour_start;
    bool open;    /* a contour accepts further segments */
    bool current; /* a current point exists, set after move_to or close */
    float cur_x, cur_y;
};

static void *default_alloc(void *ctx, void *ptr, size_t old_size, size_t new_size)
{
    (void)ctx;
    (void)old_size;
    if (new_size == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, new_size);
}

esp_err_t canvas2d_path_create(const canvas2d_path_config_t *config, canvas2d_path_handle_t *ret_handle)
{
    if (!ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    canvas2d_alloc_fn_t alloc = config && config->alloc ? config->alloc : default_alloc;
    void *ctx = config && config->alloc ? config->alloc_ctx : NULL;
    canvas2d_path_handle_t path = alloc(ctx, NULL, 0, sizeof(*path));
    if (!path) {
        return ESP_ERR_NO_MEM;
    }
    *path = (struct canvas2d_path_t) {
        .alloc = alloc, .alloc_ctx = ctx,
    };
    *ret_handle = path;
    return ESP_OK;
}

void canvas2d_path_delete(canvas2d_path_handle_t path)
{
    if (!path) {
        return;
    }
    path->alloc(path->alloc_ctx, path->points, path->capacity * sizeof(*path->points), 0);
    path->alloc(path->alloc_ctx, path, sizeof(*path), 0);
}

void canvas2d_path_reset(canvas2d_path_handle_t path)
{
    if (path) {
        path->count = 0;
        path->open = false;
        path->current = false;
    }
}

static esp_err_t reserve(canvas2d_path_handle_t path, size_t extra)
{
    if (extra > CANVAS2D_PATH_MAX_POINTS - path->count) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t needed = path->count + extra;
    if (needed <= path->capacity) {
        return ESP_OK;
    }
    size_t capacity = path->capacity ? path->capacity : PATH_INITIAL_CAPACITY;
    while (capacity < needed) {
        capacity *= 2;
    }
    capacity = capacity > CANVAS2D_PATH_MAX_POINTS ? CANVAS2D_PATH_MAX_POINTS : capacity;
    path_point_t *points = path->alloc(path->alloc_ctx, path->points, path->capacity * sizeof(*points),
                                       capacity * sizeof(*points));
    if (!points) {
        return ESP_ERR_NO_MEM;
    }
    path->points = points;
    path->capacity = capacity;
    return ESP_OK;
}

/* Callers reserve capacity first. */
static void append(canvas2d_path_handle_t path, float x, float y, uint8_t flags)
{
    if (!(flags & POINT_START) && path->count) {
        const path_point_t *last = &path->points[path->count - 1];
        if (last->x == x && last->y == y) {
            path->cur_x = x;
            path->cur_y = y;
            return;
        }
    }
    path->points[path->count++] = (path_point_t) {
        .x = x, .y = y, .flags = flags
    };
    path->cur_x = x;
    path->cur_y = y;
}

static void start_contour(canvas2d_path_handle_t path, float x, float y)
{
    if (path->open && path->count - path->contour_start == 1) {
        /* A lone move_to is replaced by the next one. */
        path->count--;
    }
    path->contour_start = path->count;
    append(path, x, y, POINT_START);
    path->open = true;
    path->current = true;
}

static bool finite2(float x, float y)
{
    return isfinite(x) && isfinite(y);
}

esp_err_t canvas2d_path_move_to(canvas2d_path_handle_t path, float x, float y)
{
    if (!path || !finite2(x, y)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = reserve(path, 1);
    if (err == ESP_OK) {
        start_contour(path, x, y);
    }
    return err;
}

/* Make sure a contour is open, continuing from the current point after close(). */
static esp_err_t ensure_open(canvas2d_path_handle_t path, size_t extra)
{
    if (!path->open && !path->current) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = reserve(path, extra + (path->open ? 0 : 1));
    if (err == ESP_OK && !path->open) {
        start_contour(path, path->cur_x, path->cur_y);
    }
    return err;
}

esp_err_t canvas2d_path_line_to(canvas2d_path_handle_t path, float x, float y)
{
    if (!path || !finite2(x, y)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!path->open && !path->current) {
        return canvas2d_path_move_to(path, x, y);
    }
    esp_err_t err = ensure_open(path, 1);
    if (err == ESP_OK) {
        append(path, x, y, 0);
    }
    return err;
}

static int curve_segments(float deviation)
{
    float n = ceilf(sqrtf(deviation / CANVAS2D_PATH_TOLERANCE));
    return n < 1 ? 1 : n > CURVE_MAX_SEGMENTS ? CURVE_MAX_SEGMENTS : (int)n;
}

esp_err_t canvas2d_path_quad_to(canvas2d_path_handle_t path, float cx, float cy, float x, float y)
{
    if (!path || !finite2(cx, cy) || !finite2(x, y)) {
        return ESP_ERR_INVALID_ARG;
    }
    float x0 = path->cur_x, y0 = path->cur_y;
    float ddx = x0 - 2 * cx + x, ddy = y0 - 2 * cy + y;
    /* Chord error of n uniform steps is |P0 - 2P1 + P2| / (4 n^2). */
    int n = curve_segments(sqrtf(ddx * ddx + ddy * ddy) * 0.25f);
    esp_err_t err = ensure_open(path, (size_t)n);
    if (err != ESP_OK) {
        return err;
    }
    for (int i = 1; i <= n; ++i) {
        float t = (float)i / n, u = 1.0f - t;
        append(path, u * u * x0 + 2 * u * t * cx + t * t * x, u * u * y0 + 2 * u * t * cy + t * t * y, 0);
    }
    return ESP_OK;
}

esp_err_t canvas2d_path_cubic_to(canvas2d_path_handle_t path, float c1x, float c1y, float c2x, float c2y, float x,
                                 float y)
{
    if (!path || !finite2(c1x, c1y) || !finite2(c2x, c2y) || !finite2(x, y)) {
        return ESP_ERR_INVALID_ARG;
    }
    float x0 = path->cur_x, y0 = path->cur_y;
    float ax = x0 - 2 * c1x + c2x, ay = y0 - 2 * c1y + c2y, bx = c1x - 2 * c2x + x, by = c1y - 2 * c2y + y;
    float m = c2d_maxf(sqrtf(ax * ax + ay * ay), sqrtf(bx * bx + by * by));
    /* Chord error of n uniform steps is at most 3 m / (4 n^2). */
    int n = curve_segments(m * 0.75f);
    esp_err_t err = ensure_open(path, (size_t)n);
    if (err != ESP_OK) {
        return err;
    }
    for (int i = 1; i <= n; ++i) {
        float t = (float)i / n, u = 1.0f - t;
        float w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
        append(path, w0 * x0 + w1 * c1x + w2 * c2x + w3 * x, w0 * y0 + w1 * c1y + w2 * c2y + w3 * y, 0);
    }
    return ESP_OK;
}

esp_err_t canvas2d_path_arc(canvas2d_path_handle_t path, float cx, float cy, float radius, float start_angle,
                            float end_angle, bool counterclockwise)
{
    if (!path || !finite2(cx, cy) || !finite2(start_angle, end_angle) || !isfinite(radius) || radius < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Canvas semantics: the sweep runs in the requested direction and is a full turn at most.
     * The difference of two finite floats is always finite in double precision. */
    double diff = counterclockwise ? (double)start_angle - end_angle : (double)end_angle - start_angle;
    float sweep = C2D_TWO_PI;
    if (diff < C2D_TWO_PI) {
        double turn = fmod(diff, C2D_TWO_PI);
        sweep = (float)(turn < 0 ? turn + C2D_TWO_PI : turn);
    }
    sweep = counterclockwise ? -sweep : sweep;
    float start = fmodf(start_angle, C2D_TWO_PI);
    int n = c2d_arc_segments(radius, sweep, C2D_ARC_MAX_SEGMENTS);
    esp_err_t err = reserve(path, (size_t)n + 1);
    if (err != ESP_OK) {
        return err;
    }
    float x = cx + radius * cosf(start), y = cy + radius * sinf(start);
    if (path->open) {
        append(path, x, y, 0);
    } else {
        start_contour(path, x, y);
    }
    for (int i = 1; i <= n; ++i) {
        float a = start + sweep * ((float)i / n);
        append(path, cx + radius * cosf(a), cy + radius * sinf(a), 0);
    }
    return ESP_OK;
}

void canvas2d_path_close(canvas2d_path_handle_t path)
{
    if (!path || !path->open) {
        return;
    }
    path->points[path->count - 1].flags |= POINT_CLOSE;
    path->cur_x = path->points[path->contour_start].x;
    path->cur_y = path->points[path->contour_start].y;
    path->open = false;
}

/* Iterate contours as [start, end) point ranges. */
static size_t contour_end(canvas2d_path_handle_t path, size_t start)
{
    size_t end = start + 1;
    while (end < path->count && !(path->points[end].flags & POINT_START)) {
        end++;
    }
    return end;
}

static bool path_in_range(canvas2d_path_handle_t path, const c2d_state_t *s)
{
    for (size_t i = 0; i < path->count; ++i) {
        float x = path->points[i].x, y = path->points[i].y;
        if (!c2d_in_range(c2d_map_x(s, x, y)) || !c2d_in_range(c2d_map_y(s, x, y))) {
            return false;
        }
    }
    return true;
}

esp_err_t canvas2d_fill_path(canvas2d_handle_t handle, canvas2d_path_handle_t path, const canvas2d_paint_t *paint)
{
    if (!handle || !path || !paint) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    const c2d_state_t *s = &handle->state;
    if (!c2d_blitter_init(&b, handle, paint) || !path_in_range(path, s)) {
        return ESP_OK;
    }
    c2d_raster_reset(handle);
    for (size_t start = 0; start < path->count;) {
        size_t end = contour_end(path, start);
        for (size_t i = start; i < end; ++i) {
            const path_point_t *a = &path->points[i], *p = &path->points[i + 1 < end ? i + 1 : start];
            esp_err_t err = c2d_raster_edge(handle, c2d_map_x(s, a->x, a->y), c2d_map_y(s, a->x, a->y),
                                            c2d_map_x(s, p->x, p->y), c2d_map_y(s, p->x, p->y));
            if (err != ESP_OK) {
                return err;
            }
        }
        start = end;
    }
    c2d_raster_fill(handle, &b);
    return ESP_OK;
}

/*
 * Stroke geometry is built either in device pixels, or under a rotating or non-uniform transform in user
 * coordinates, so that the width follows the transform, and mapped piece by piece.
 */
typedef struct {
    canvas2d_handle_t canvas;
    const c2d_state_t *map; /* NULL when points are already device pixels */
    float hw;               /* half width in point units */
    float stretch;          /* device pixels per point unit, for round segment counts */
    canvas2d_cap_t cap;
    canvas2d_join_t join;
} stroker_t;

/* Add a convex piece of the stroke with positive orientation so overlapping pieces form a union. */
static esp_err_t add_piece(const stroker_t *st, const float *points, int n)
{
    float mapped[(JOIN_MAX_SEGMENTS + 2) * 2];
    const float *xy = points;
    if (st->map) {
        for (int k = 0; k < n; ++k) {
            mapped[k * 2] = c2d_map_x(st->map, points[k * 2], points[k * 2 + 1]);
            mapped[k * 2 + 1] = c2d_map_y(st->map, points[k * 2], points[k * 2 + 1]);
        }
        xy = mapped;
    }
    float area2 = 0;
    for (int k = 0; k < n; ++k) {
        const float *a = xy + k * 2, *p = xy + ((k + 1) % n) * 2;
        area2 += a[0] * p[1] - p[0] * a[1];
    }
    if (fabsf(area2) < EPSILON) {
        return ESP_OK;
    }
    for (int k = 0; k < n; ++k) {
        int i = area2 > 0 ? k : n - 1 - k, j = area2 > 0 ? (k + 1) % n : (2 * n - 2 - k) % n;
        esp_err_t err = c2d_raster_edge(st->canvas, xy[i * 2], xy[i * 2 + 1], xy[j * 2], xy[j * 2 + 1]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

/* Fan of the circle around (px, py) from angle a0 sweeping by `sweep` radians, closed through the center. */
static esp_err_t add_wedge(const stroker_t *st, float px, float py, float a0, float sweep, int limit)
{
    float xy[(JOIN_MAX_SEGMENTS + 2) * 2];
    int n = c2d_arc_segments(st->hw * st->stretch, sweep, limit), count = 0;
    xy[count++] = px;
    xy[count++] = py;
    for (int i = 0; i <= n; ++i) {
        float a = a0 + sweep * ((float)i / n);
        xy[count++] = px + st->hw * cosf(a);
        xy[count++] = py + st->hw * sinf(a);
    }
    return add_piece(st, xy, count / 2);
}

static esp_err_t add_join(const stroker_t *st, float px, float py, float d0x, float d0y, float d1x, float d1y)
{
    float cross = d0x * d1y - d0y * d1x, dot = d0x * d1x + d0y * d1y;
    if (fabsf(cross) < EPSILON && dot > 0) {
        return ESP_OK;
    }
    /* The outer side of the turn is opposite to the turn direction. */
    float s = cross > 0 ? -st->hw : st->hw;
    float ax = px - d0y * s, ay = py + d0x * s, bx = px - d1y * s, by = py + d1x * s;
    if (st->join == CANVAS2D_JOIN_ROUND) {
        float a0 = atan2f(ay - py, ax - px), a1 = atan2f(by - py, bx - px), sweep = a1 - a0;
        sweep = sweep > C2D_PI ? sweep - C2D_TWO_PI : sweep < -C2D_PI ? sweep + C2D_TWO_PI : sweep;
        return add_wedge(st, px, py, a0, sweep, JOIN_MAX_SEGMENTS);
    }
    /* cos(phi / 2) between the normals is the inverse of the miter length ratio. */
    float half_cos = sqrtf(c2d_maxf(0, (1.0f + dot) * 0.5f));
    if (st->join == CANVAS2D_JOIN_MITER && half_cos * CANVAS2D_MITER_LIMIT > 1.0f) {
        float k = s / (1.0f + dot);
        float quad[] = {px, py, ax, ay, px - (d0y + d1y) * k, py + (d0x + d1x) * k, bx, by};
        return add_piece(st, quad, 4);
    }
    float tri[] = {px, py, ax, ay, bx, by};
    return add_piece(st, tri, 3);
}

/* Cap at (px, py) for a contour leaving in direction (dx, dy). */
static esp_err_t add_cap(const stroker_t *st, float px, float py, float dx, float dy)
{
    float hw = st->hw;
    if (st->cap == CANVAS2D_CAP_ROUND) {
        return add_wedge(st, px, py, atan2f(dx, -dy), C2D_PI, CAP_SEGMENTS);
    }
    if (st->cap == CANVAS2D_CAP_SQUARE) {
        float nx = -dy * hw, ny = dx * hw, bx = px - dx * hw, by = py - dy * hw;
        float quad[] = {px + nx, py + ny, bx + nx, by + ny, bx - nx, by - ny, px - nx, py - ny};
        return add_piece(st, quad, 4);
    }
    return ESP_OK;
}

static esp_err_t stroke_dot(const stroker_t *st, float px, float py)
{
    float hw = st->hw;
    if (st->cap == CANVAS2D_CAP_ROUND) {
        return add_wedge(st, px, py, 0, C2D_TWO_PI, JOIN_MAX_SEGMENTS);
    }
    if (st->cap == CANVAS2D_CAP_SQUARE) {
        float quad[] = {px - hw, py - hw, px + hw, py - hw, px + hw, py + hw, px - hw, py + hw};
        return add_piece(st, quad, 4);
    }
    return ESP_OK;
}

/* A path point in the stroker's units: device pixels, or user coordinates when the pieces are mapped later. */
static void stroke_point(const stroker_t *st, const path_point_t *p, float *x, float *y)
{
    const c2d_state_t *s = &st->canvas->state;
    *x = st->map ? p->x : c2d_map_x(s, p->x, p->y);
    *y = st->map ? p->y : c2d_map_y(s, p->x, p->y);
}

static esp_err_t stroke_contour(const stroker_t *st, const path_point_t *pts, size_t n, bool closed)
{
    if (closed && n > 2 && pts[n - 1].x == pts[0].x && pts[n - 1].y == pts[0].y) {
        n--;
    }
    float x0, y0;
    stroke_point(st, &pts[0], &x0, &y0);
    if (n == 1) {
        return stroke_dot(st, x0, y0);
    }
    size_t segments = closed ? n : n - 1;
    float first_dx = 0, first_dy = 0, prev_dx = 0, prev_dy = 0, hw = st->hw;
    bool started = false;
    for (size_t i = 0; i < segments; ++i) {
        float ax, ay, bx, by;
        stroke_point(st, &pts[i], &ax, &ay);
        stroke_point(st, &pts[(i + 1) % n], &bx, &by);
        float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy);
        if (len < EPSILON) {
            continue;
        }
        dx /= len;
        dy /= len;
        float nx = -dy * hw, ny = dx * hw;
        float quad[] = {ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny};
        esp_err_t err = add_piece(st, quad, 4);
        if (err == ESP_OK && started) {
            err = add_join(st, ax, ay, prev_dx, prev_dy, dx, dy);
        } else if (err == ESP_OK) {
            first_dx = dx;
            first_dy = dy;
            started = true;
            if (!closed) {
                err = add_cap(st, ax, ay, dx, dy);
            }
        }
        if (err != ESP_OK) {
            return err;
        }
        prev_dx = dx;
        prev_dy = dy;
    }
    if (!started) {
        return stroke_dot(st, x0, y0);
    }
    if (closed) {
        return add_join(st, x0, y0, prev_dx, prev_dy, first_dx, first_dy);
    }
    float lx, ly;
    stroke_point(st, &pts[n - 1], &lx, &ly);
    return add_cap(st, lx, ly, -prev_dx, -prev_dy);
}

esp_err_t canvas2d_stroke_path(canvas2d_handle_t handle, canvas2d_path_handle_t path, const canvas2d_paint_t *paint)
{
    if (!handle || !path || !paint) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    const c2d_state_t *s = &handle->state;
    if (!(paint->width > 0) || !c2d_blitter_init(&b, handle, paint) || !path_in_range(path, s)) {
        return ESP_OK;
    }
    stroker_t st = {.canvas = handle, .cap = paint->cap, .join = paint->join, .stretch = 1.0f};
    if (c2d_uniform(s)) {
        st.hw = c2d_minf(paint->width * s->m.a, C2D_COORD_MAX) * 0.5f;
    } else {
        st.map = s;
        st.stretch = c2d_stretch(s);
        st.hw = c2d_minf(paint->width, C2D_COORD_MAX / st.stretch) * 0.5f;
    }
    c2d_raster_reset(handle);
    for (size_t start = 0; start < path->count;) {
        size_t end = contour_end(path, start);
        bool closed = (path->points[end - 1].flags & POINT_CLOSE) != 0;
        esp_err_t err = stroke_contour(&st, path->points + start, end - start, closed);
        if (err != ESP_OK) {
            return err;
        }
        start = end;
    }
    c2d_raster_fill(handle, &b);
    return ESP_OK;
}
