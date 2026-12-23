/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

#include <stdlib.h>
#include <string.h>

#define EDGE_INITIAL_CAPACITY 64
/* Residual winding below this magnitude after the last edge of a row is float noise, not coverage. */
#define COVERAGE_EPSILON (0.5f / 255.0f)

void c2d_raster_reset(canvas2d_handle_t c)
{
    c->edge_count = 0;
}

static esp_err_t reserve_edge_buf(c2d_edge_t **edges, size_t *capacity, size_t needed)
{
    if (needed <= *capacity) {
        return ESP_OK;
    }
    if (*capacity >= C2D_MAX_EDGES) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t next = *capacity ? *capacity * 2 : EDGE_INITIAL_CAPACITY;
    next = next > C2D_MAX_EDGES ? C2D_MAX_EDGES : next;
    c2d_edge_t *grown = realloc(*edges, next * sizeof(*grown));
    if (!grown) {
        return ESP_ERR_NO_MEM;
    }
    *edges = grown;
    *capacity = next;
    return ESP_OK;
}

static esp_err_t reserve_edge(canvas2d_handle_t c)
{
    if (c->edge_count < c->edge_capacity) {
        return ESP_OK;
    }
    size_t capacity = c->edge_capacity;
    esp_err_t err = reserve_edge_buf(&c->edges, &capacity, c->edge_count + 1);
    if (err != ESP_OK) {
        return err;
    }
    uint16_t *active = realloc(c->active, capacity * sizeof(*active));
    if (!active) {
        return ESP_ERR_NO_MEM;
    }
    c->active = active;
    c->edge_capacity = capacity;
    return ESP_OK;
}

/* Store an edge top to bottom; dir keeps the winding of the original orientation. */
static esp_err_t push_edge_buf(c2d_edge_t **edges, size_t *count, size_t *capacity,
                               float x0, float y0, float x1, float y1, float dir)
{
    if (y0 == y1) {
        return ESP_OK;
    }
    esp_err_t err = reserve_edge_buf(edges, capacity, *count + 1);
    if (err != ESP_OK) {
        return err;
    }
    c2d_edge_t *e = &(*edges)[(*count)++];
    if (y0 < y1) {
        *e = (c2d_edge_t) {
            .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .dir = dir
        };
    } else {
        *e = (c2d_edge_t) {
            .x0 = x1, .y0 = y1, .x1 = x0, .y1 = y0, .dir = dir
        };
    }
    return ESP_OK;
}

esp_err_t c2d_raster_clip_edge(c2d_edge_t **edges, size_t *count, size_t *capacity,
                               float left, float top, float right, float bottom,
                               float x0, float y0, float x1, float y1)
{
    if ((y0 <= top && y1 <= top) || (y0 >= bottom && y1 >= bottom) || y0 == y1) {
        return ESP_OK;
    }
    if (x0 >= right && x1 >= right) {
        return ESP_OK;
    }
    float dir = y1 > y0 ? 1.0f : -1.0f;
    if (x0 > x1) {
        float tx = x0, ty = y0;
        x0 = x1;
        y0 = y1;
        x1 = tx;
        y1 = ty;
    }
    if (x1 <= left) {
        return push_edge_buf(edges, count, capacity, left, y0, left, y1, dir);
    }
    float slope = (y1 - y0) / (x1 - x0);
    if (x0 < left) {
        float ym = y0 + (left - x0) * slope;
        esp_err_t err = push_edge_buf(edges, count, capacity, left, y0, left, ym, dir);
        if (err != ESP_OK) {
            return err;
        }
        x0 = left;
        y0 = ym;
    }
    if (x1 > right) {
        y1 = y0 + (right - x0) * slope;
        x1 = right;
    }
    return push_edge_buf(edges, count, capacity, x0, y0, x1, y1, dir);
}

static esp_err_t push_edge(canvas2d_handle_t c, float x0, float y0, float x1, float y1, float dir)
{
    if (y0 == y1) {
        return ESP_OK;
    }
    esp_err_t err = reserve_edge(c);
    if (err != ESP_OK) {
        return err;
    }
    c2d_edge_t *e = &c->edges[c->edge_count++];
    if (y0 < y1) {
        *e = (c2d_edge_t) {
            .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .dir = dir
        };
    } else {
        *e = (c2d_edge_t) {
            .x0 = x1, .y0 = y1, .x1 = x0, .y1 = y0, .dir = dir
        };
    }
    return ESP_OK;
}

/*
 * Edges are clipped to the clip columns: parts left of the clip collapse onto its left boundary, which keeps
 * the winding of every visible pixel, and parts right of it never reach a visible pixel.
 */
esp_err_t c2d_raster_edge(canvas2d_handle_t c, float x0, float y0, float x1, float y1)
{
    const c2d_state_t *s = &c->state;
    float top = (float)s->clip_y0, bottom = (float)s->clip_y1;
    if ((y0 <= top && y1 <= top) || (y0 >= bottom && y1 >= bottom) || y0 == y1) {
        return ESP_OK;
    }
    float left = (float)s->clip_x0, right = (float)s->clip_x1;
    if (x0 >= right && x1 >= right) {
        return ESP_OK;
    }
    float dir = y1 > y0 ? 1.0f : -1.0f;
    if (x0 > x1) {
        float tx = x0, ty = y0;
        x0 = x1;
        y0 = y1;
        x1 = tx;
        y1 = ty;
    }
    if (x1 <= left) {
        return push_edge(c, left, y0, left, y1, dir);
    }
    float slope = (y1 - y0) / (x1 - x0);
    if (x0 < left) {
        float ym = y0 + (left - x0) * slope;
        esp_err_t err = push_edge(c, left, y0, left, ym, dir);
        if (err != ESP_OK) {
            return err;
        }
        x0 = left;
        y0 = ym;
    }
    if (x1 > right) {
        y1 = y0 + (right - x0) * slope;
        x1 = right;
    }
    return push_edge(c, x0, y0, x1, y1, dir);
}

esp_err_t c2d_raster_polygon(canvas2d_handle_t c, const float *xy, size_t count)
{
    const c2d_state_t *s = &c->state;
    for (size_t k = 0; k < count; ++k) {
        size_t next = k + 1 == count ? 0 : k + 1;
        const float *a = xy + k * 2, *p = xy + next * 2;
        float x0 = c2d_map_x(s, a[0], a[1]), y0 = c2d_map_y(s, a[0], a[1]);
        float x1 = c2d_map_x(s, p[0], p[1]), y1 = c2d_map_y(s, p[0], p[1]);
        if (!c2d_in_range(x0) || !c2d_in_range(y0) || !c2d_in_range(x1) || !c2d_in_range(y1)) {
            return ESP_ERR_INVALID_ARG;
        }
        esp_err_t err = c2d_raster_edge(c, x0, y0, x1, y1);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static int compare_edges(const void *a, const void *b)
{
    float ya = ((const c2d_edge_t *)a)->y0, yb = ((const c2d_edge_t *)b)->y0;
    return ya < yb ? -1 : ya > yb;
}

/*
 * Signed area of one edge within row [y, y + 1), accumulated into cells indexed from the clip's left column.
 * Crossings are clamped to the clip columns the edge was clipped to: fused multiply-add rounding can push an
 * interpolated x just outside them, which would index cells out of bounds.
 */
static C2D_HOT_O2 void accumulate(float *cells, int base, float right, const c2d_edge_t *e, float y, int *lo, int *hi)
{
    float ya = c2d_maxf(e->y0, y), yb = c2d_minf(e->y1, y + 1.0f);
    float dy = yb - ya;
    if (dy <= 0) {
        return;
    }
    float dxdy = (e->x1 - e->x0) / (e->y1 - e->y0);
    float left = (float)base;
    float xa = c2d_maxf(left, c2d_minf(right, e->x0 + (ya - e->y0) * dxdy));
    float xb = c2d_maxf(left, c2d_minf(right, e->x0 + (yb - e->y0) * dxdy));
    float d = dy * e->dir;
    float x0 = c2d_minf(xa, xb), x1 = c2d_maxf(xa, xb);
    int x0i = c2d_floor(x0), x1i = c2d_ceil(x1);
    float *row = cells - base;
    if (x1i <= x0i + 1) {
        float xm = 0.5f * (xa + xb) - (float)x0i;
        row[x0i] += d - d * xm;
        row[x0i + 1] += d * xm;
    } else {
        float s = 1.0f / (x1 - x0), x0f = x0 - (float)x0i, x1f = x1 - (float)x1i + 1.0f;
        float a0 = 0.5f * s * (1.0f - x0f) * (1.0f - x0f), am = 0.5f * s * x1f * x1f;
        row[x0i] += d * a0;
        if (x1i == x0i + 2) {
            row[x0i + 1] += d * (1.0f - a0 - am);
        } else {
            float a1 = s * (1.5f - x0f);
            row[x0i + 1] += d * (a1 - a0);
            for (int xi = x0i + 2; xi < x1i - 1; ++xi) {
                row[xi] += d * s;
            }
            float a2 = a1 + (float)(x1i - x0i - 3) * s;
            row[x1i - 1] += d * (1.0f - a2 - am);
        }
        row[x1i] += d * am;
    }
    int last = x1i > x0i + 1 ? x1i : x0i + 1;
    *lo = x0i < *lo ? x0i : *lo;
    *hi = last > *hi ? last : *hi;
}

static inline uint8_t winding_coverage(const c2d_blitter_t *b, float winding)
{
    return c2d_quantize(b, fabsf(winding));
}

/* Sweep one accumulated row into the row writer; uniform stretches become spans. Returns the blended extent. */
static C2D_HOT_O2 void sweep_row(const c2d_blitter_t *b, float *cells, int base, int lo, int hi, int y, int *left, int *right)
{
    int clip_x1 = b->canvas->state.clip_x1;
    float *row = cells - base;
    float winding = 0;
    c2d_row_t out;
    c2d_row_begin(&out, b, y);
    hi = hi >= clip_x1 ? clip_x1 - 1 : hi;
    *left = clip_x1;
    *right = lo;
    int x = lo;
    while (x <= hi) {
        winding += row[x];
        uint8_t q = winding_coverage(b, winding);
        int end = x + 1;
        while (end <= hi && row[end] == 0.0f) {
            end++;
        }
        if (q) {
            *left = x < *left ? x : *left;
            *right = end;
        }
        if (end - x > 1) {
            c2d_row_run_q(&out, x, end, q);
        } else {
            c2d_row_pixel_q(&out, x, q);
        }
        x = end;
    }
    /* Shapes cut by the right clip edge keep their winding up to the clip boundary. */
    uint8_t q = winding_coverage(b, winding);
    if (fabsf(winding) > COVERAGE_EPSILON && q && hi + 1 < clip_x1) {
        c2d_row_run_q(&out, hi + 1, clip_x1, q);
        *left = hi + 1 < *left ? hi + 1 : *left;
        *right = clip_x1;
    }
    c2d_row_flush(&out);
}

void c2d_raster_fill(canvas2d_handle_t c, const c2d_blitter_t *b)
{
    if (!c->edge_count) {
        return;
    }
    const c2d_state_t *s = &c->state;
    qsort(c->edges, c->edge_count, sizeof(*c->edges), compare_edges);
    float bottom = c->edges[0].y1;
    for (size_t i = 1; i < c->edge_count; ++i) {
        bottom = c2d_maxf(bottom, c->edges[i].y1);
    }
    int j0 = c2d_clampi(c2d_floor(c->edges[0].y0), s->clip_y0, s->clip_y1);
    int j1 = c2d_clampi(c2d_ceil(bottom), s->clip_y0, s->clip_y1);
    int base = s->clip_x0, mark_x0 = s->clip_x1, mark_x1 = s->clip_x0, mark_y0 = j1, mark_y1 = j0;
    size_t next = 0, active = 0;
    for (int j = j0; j < j1; ++j) {
        float y = (float)j;
        while (next < c->edge_count && c->edges[next].y0 < y + 1.0f) {
            c->active[active++] = (uint16_t)next++;
        }
        int lo = INT32_MAX, hi = INT32_MIN;
        for (size_t k = 0; k < active;) {
            const c2d_edge_t *e = &c->edges[c->active[k]];
            if (e->y1 <= y) {
                c->active[k] = c->active[--active];
                continue;
            }
            accumulate(c->cells, base, (float)s->clip_x1, e, y, &lo, &hi);
            ++k;
        }
        if (lo <= hi) {
            int left, right;
            sweep_row(b, c->cells, base, lo, hi, j, &left, &right);
            memset(c->cells + (lo - base), 0, (size_t)(hi - lo + 1) * sizeof(*c->cells));
            if (left < right) {
                mark_x0 = left < mark_x0 ? left : mark_x0;
                mark_x1 = right > mark_x1 ? right : mark_x1;
                mark_y0 = j < mark_y0 ? j : mark_y0;
                mark_y1 = j + 1;
            }
        }
    }
    c2d_mark(c, (float)mark_x0, (float)mark_y0, (float)mark_x1, (float)mark_y1);
}

/* Rasterize clipped edges in [0, width) x [0, height) into an 8-bit coverage bitmap using the nonzero rule. */
esp_err_t c2d_raster_alpha(c2d_edge_t *edges, size_t count, int width, int height, uint8_t *alpha)
{
    if (width <= 0 || height <= 0 || !alpha) {
        return ESP_OK;
    }
    memset(alpha, 0, (size_t)width * (size_t)height);
    if (!count || !edges) {
        return ESP_OK;
    }
    float *cells = calloc((size_t)width + 2U, sizeof(*cells));
    uint16_t *active = malloc(count * sizeof(*active));
    if (!cells || !active) {
        free(cells);
        cells = NULL;
        free(active);
        active = NULL;
        return ESP_ERR_NO_MEM;
    }
    qsort(edges, count, sizeof(*edges), compare_edges);
    float bottom = edges[0].y1;
    for (size_t i = 1; i < count; ++i) {
        bottom = c2d_maxf(bottom, edges[i].y1);
    }
    int j0 = c2d_clampi(c2d_floor(edges[0].y0), 0, height);
    int j1 = c2d_clampi(c2d_ceil(bottom), 0, height);
    size_t next = 0, active_cnt = 0;
    for (int j = j0; j < j1; ++j) {
        float y = (float)j;
        while (next < count && edges[next].y0 < y + 1.0f) {
            active[active_cnt++] = (uint16_t)next++;
        }
        int lo = INT32_MAX, hi = INT32_MIN;
        for (size_t k = 0; k < active_cnt;) {
            const c2d_edge_t *e = &edges[active[k]];
            if (e->y1 <= y) {
                active[k] = active[--active_cnt];
                continue;
            }
            accumulate(cells, 0, (float)width, e, y, &lo, &hi);
            ++k;
        }
        if (lo <= hi) {
            uint8_t *out = alpha + (size_t)j * (size_t)width;
            int end = hi >= width ? width - 1 : hi;
            float winding = 0.0f;
            for (int x = lo; x <= end; ++x) {
                winding += cells[x];
                float cov = fabsf(winding);
                out[x] = cov <= 0.0f ? 0 : cov >= 1.0f ? 255 : (uint8_t)(cov * 255.0f + 0.5f);
            }
            if (fabsf(winding) > COVERAGE_EPSILON && end + 1 < width) {
                float cov = fabsf(winding);
                uint8_t q = cov >= 1.0f ? 255 : (uint8_t)(cov * 255.0f + 0.5f);
                memset(out + end + 1, q, (size_t)(width - end - 1));
            }
            memset(cells + lo, 0, (size_t)(hi - lo + 1) * sizeof(*cells));
        }
    }
    free(cells);
    cells = NULL;
    free(active);
    active = NULL;
    return ESP_OK;
}

esp_err_t canvas2d_fill_polygon(canvas2d_handle_t handle, const float *xy, size_t count, const canvas2d_paint_t *paint)
{
    if (!handle || !xy || !paint) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count > C2D_MAX_EDGES) {
        return ESP_ERR_INVALID_SIZE;
    }
    for (size_t k = 0; k < count * 2; ++k) {
        if (!isfinite(xy[k])) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    c2d_blitter_t b;
    if (count < 3 || !c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    if (count <= C2D_CONVEX_MAX_POINTS) {
        float device[C2D_CONVEX_MAX_POINTS * 2];
        bool in_range = true;
        for (size_t k = 0; k < count; ++k) {
            device[k * 2] = c2d_map_x(&handle->state, xy[k * 2], xy[k * 2 + 1]);
            device[k * 2 + 1] = c2d_map_y(&handle->state, xy[k * 2], xy[k * 2 + 1]);
            in_range = in_range && c2d_in_range(device[k * 2]) && c2d_in_range(device[k * 2 + 1]);
        }
        if (!in_range) {
            return ESP_OK;
        }
        if (c2d_fill_convex(&b, device, (int)count)) {
            return ESP_OK;
        }
    }
    c2d_raster_reset(handle);
    esp_err_t err = c2d_raster_polygon(handle, xy, count);
    if (err == ESP_ERR_INVALID_ARG) {
        return ESP_OK;
    }
    if (err == ESP_OK) {
        c2d_raster_fill(handle, &b);
    }
    return err;
}
