/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

/* Below this radius the first-order circle distance approximation is too coarse. */
#define APPROX_MIN_RADIUS 2.0f
#define HALF_PI 1.5707963f
#define EPSILON 1e-6f

static inline float clamp01(float v)
{
    return v < 0 ? 0 : v > 1.0f ? 1.0f : v;
}

static bool is_integral(float v)
{
    return v == (float)c2d_floor(v);
}

/* Rows [j0, j1) of the clip that intersect [top, bottom). */
static bool clip_rows(const c2d_blitter_t *b, float top, float bottom, int *j0, int *j1)
{
    const c2d_state_t *s = &b->canvas->state;
    *j0 = c2d_floor(c2d_maxf(top, (float)s->clip_y0));
    *j1 = c2d_ceil(c2d_minf(bottom, (float)s->clip_y1));
    return *j0 < *j1;
}

/* Pixel columns whose centers lie strictly inside (c - half, c + half). */
static inline void open_range(float c, float half, int *lo, int *hi)
{
    *lo = c2d_floor(c - half - 0.5f) + 1;
    *hi = c2d_ceil(c + half - 0.5f) - 1;
}

/* Pixel columns whose centers lie inside [c0, c1]. */
static inline void closed_range(float c0, float c1, int *lo, int *hi)
{
    *lo = c2d_ceil(c0 - 0.5f);
    *hi = c2d_floor(c1 - 0.5f);
}

static inline void clamp_columns(const c2d_blitter_t *b, int *lo, int *hi)
{
    const c2d_state_t *s = &b->canvas->state;
    *lo = *lo < s->clip_x0 ? s->clip_x0 : *lo;
    *hi = *hi >= s->clip_x1 ? s->clip_x1 - 1 : *hi;
}

/* Signed distance to a circle edge of radius r from the squared distance d2. */
static inline float circle_distance(float d2, float r, float inv2r)
{
    return r >= APPROX_MIN_RADIUS ? (d2 - r * r) * inv2r : sqrtf(d2) - r;
}

/* Coverage of pixel span [i, i + 1) by the interval [lo, hi). */
static inline float overlap(int i, float lo, float hi)
{
    return clamp01(c2d_minf((float)(i + 1), hi) - c2d_maxf((float)i, lo));
}

static inline bool finite2(float a, float b)
{
    return isfinite(a) && isfinite(b);
}

/* Analytic shapes run under uniform transforms only; see c2d_uniform(). */
static bool to_device(canvas2d_handle_t c, float *x, float *y)
{
    float ux = *x, uy = *y;
    *x = c2d_map_x(&c->state, ux, uy);
    *y = c2d_map_y(&c->state, ux, uy);
    return c2d_in_range(*x) && c2d_in_range(*y);
}

/* Device size of a user length; non-finite lengths stay non-finite so callers reject them. */
static inline float to_device_length(canvas2d_handle_t c, float length)
{
    return length * c->state.m.a;
}

/* Rounded rectangle contour clockwise from the top edge, or counterclockwise for a hole. */
static void outline_rrect(c2d_outline_t *o, float L, float T, float R, float B, float rad, bool hole)
{
    /* Corner centers clockwise from the top right; corner k starts at angle (k - 1) quarter turns. */
    const float cx[] = {R - rad, R - rad, L + rad, L + rad}, cy[] = {T + rad, B - rad, B - rad, T + rad};
    c2d_outline_close(o);
    for (int k = 0; k < 4; ++k) {
        int i = hole ? 3 - k : k;
        float a0 = (float)(i - 1) * HALF_PI + (hole ? HALF_PI : 0);
        c2d_outline_arc(o, cx[i], cy[i], rad, a0, hole ? -HALF_PI : HALF_PI);
    }
    c2d_outline_close(o);
}

static void outline_circle(c2d_outline_t *o, float cx, float cy, float radius, bool hole)
{
    c2d_outline_close(o);
    c2d_outline_arc(o, cx, cy, radius, 0, hole ? -C2D_TWO_PI : C2D_TWO_PI);
    c2d_outline_close(o);
}

/* Rounded rectangle under a rotating or non-uniform transform; a positive width strokes inside the bounds. */
static esp_err_t outline_round_rect(canvas2d_handle_t c, float x, float y, float w, float h, float radius, float width,
                                    const canvas2d_paint_t *paint)
{
    c2d_blitter_t b;
    if (!c2d_blitter_init(&b, c, paint)) {
        return ESP_OK;
    }
    c2d_outline_t o;
    c2d_outline_begin(&o, c);
    float rad = c2d_maxf(0, c2d_minf(radius, c2d_minf(w, h) * 0.5f));
    outline_rrect(&o, x, y, x + w, y + h, rad, false);
    if (width > 0 && width * 2 < c2d_minf(w, h)) {
        outline_rrect(&o, x + width, y + width, x + w - width, y + h - width, c2d_maxf(0, rad - width), true);
    }
    return c2d_outline_fill(&o, &b);
}

/* Disc, or ring when inner is positive, under a rotating or non-uniform transform. */
static esp_err_t outline_ring(canvas2d_handle_t c, float cx, float cy, float outer, float inner,
                              const canvas2d_paint_t *paint)
{
    c2d_blitter_t b;
    if (!c2d_blitter_init(&b, c, paint)) {
        return ESP_OK;
    }
    c2d_outline_t o;
    c2d_outline_begin(&o, c);
    outline_circle(&o, cx, cy, outer, false);
    if (inner > 0) {
        outline_circle(&o, cx, cy, inner, true);
    }
    return c2d_outline_fill(&o, &b);
}

/* Cap at (px, py) whose stroke runs along the unit vector (ux, uy) away from the cap. */
static void outline_cap(c2d_outline_t *o, float px, float py, float ux, float uy, float half, canvas2d_cap_t cap)
{
    if (cap == CANVAS2D_CAP_ROUND) {
        outline_circle(o, px, py, half, false);
    } else if (cap == CANVAS2D_CAP_SQUARE) {
        float nx = -uy * half, ny = ux * half, bx = px - ux * half, by = py - uy * half;
        const float quad[] = {px + nx, py + ny, bx + nx, by + ny, bx - nx, by - ny, px - nx, py - ny};
        c2d_outline_polygon(o, quad, 4);
    }
}

/* Arc stroke under a rotating or non-uniform transform; sweep is in (0, 2 pi) radians or a full turn. */
static esp_err_t outline_arc_stroke(canvas2d_handle_t c, float cx, float cy, float radius, float start,
                                    float sweep, const canvas2d_paint_t *paint)
{
    c2d_blitter_t b;
    if (!c2d_blitter_init(&b, c, paint)) {
        return ESP_OK;
    }
    float half = c2d_minf(paint->width, 2.0f * radius) * 0.5f, outer = radius + half, inner = radius - half;
    c2d_outline_t o;
    c2d_outline_begin(&o, c);
    if (sweep >= C2D_TWO_PI) {
        outline_circle(&o, cx, cy, outer, false);
        if (inner > 0) {
            outline_circle(&o, cx, cy, inner, true);
        }
        return c2d_outline_fill(&o, &b);
    }
    float a0 = fmodf(start, C2D_TWO_PI), a1 = a0 + sweep;
    c2d_outline_arc(&o, cx, cy, outer, a0, sweep);
    c2d_outline_arc(&o, cx, cy, inner, a1, -sweep);
    c2d_outline_close(&o);
    float s0 = sinf(a0), c0 = cosf(a0), s1 = sinf(a1), c1 = cosf(a1);
    /* Tangents point along increasing angle; the stroke leaves the start cap forward and the end cap backward. */
    outline_cap(&o, cx + radius * c0, cy + radius * s0, -s0, c0, half, paint->cap);
    outline_cap(&o, cx + radius * c1, cy + radius * s1, s1, -c1, half, paint->cap);
    return c2d_outline_fill(&o, &b);
}

/* Line stroke under a rotating or non-uniform transform. */
static esp_err_t outline_line(canvas2d_handle_t c, float x0, float y0, float x1, float y1, const canvas2d_paint_t *paint)
{
    float half = paint->width * 0.5f, dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    canvas2d_cap_t cap = paint->cap;
    c2d_blitter_t b;
    if ((len < EPSILON && cap == CANVAS2D_CAP_BUTT) || !c2d_blitter_init(&b, c, paint)) {
        return ESP_OK;
    }
    c2d_outline_t o;
    c2d_outline_begin(&o, c);
    float ux = len >= EPSILON ? dx / len : 1.0f, uy = len >= EPSILON ? dy / len : 0.0f;
    if (len >= EPSILON) {
        float nx = -uy * half, ny = ux * half;
        const float quad[] = {x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny};
        c2d_outline_polygon(&o, quad, 4);
    }
    outline_cap(&o, x0, y0, ux, uy, half, cap);
    if (len >= EPSILON || cap == CANVAS2D_CAP_SQUARE) {
        outline_cap(&o, x1, y1, -ux, -uy, half, cap);
    }
    return c2d_outline_fill(&o, &b);
}

/* Corner rows of a rounded rectangle: circular ends around a constant-coverage middle. */
static void rrect_corner_row(c2d_row_t *row, float ady, float vs, float ccx_l, float ccx_r, float rad, float inv2r)
{
    const c2d_blitter_t *b = row->b;
    float out2 = (rad + 0.5f) * (rad + 0.5f) - ady * ady;
    float dx_max = out2 > 0 ? sqrtf(out2) : 0;
    float dx_full = rad - 0.5f > ady ? sqrtf((rad - 0.5f) * (rad - 0.5f) - ady * ady) : -1.0f;
    float mid_cov = dx_full >= 0 ? 1.0f : vs;
    float spread = dx_full > 0 ? dx_full : 0;
    int mlo, mhi, elo = c2d_floor(ccx_l - dx_max - 0.5f) + 1, ehi = c2d_ceil(ccx_r + dx_max - 0.5f) - 1;
    closed_range(ccx_l - spread, ccx_r + spread, &mlo, &mhi);
    clamp_columns(b, &elo, &ehi);
    float ady2 = ady * ady;
    for (int i = elo; i < mlo && i <= ehi; ++i) {
        float dx = i + 0.5f - ccx_l;
        c2d_row_pixel(row, i, c2d_minf(0.5f - circle_distance(dx * dx + ady2, rad, inv2r), vs));
    }
    if (mid_cov > 0) {
        c2d_row_run(row, mlo, mhi + 1, mid_cov);
    }
    for (int i = mhi + 1 > elo ? mhi + 1 : elo; i <= ehi; ++i) {
        float dx = i + 0.5f - ccx_r;
        c2d_row_pixel(row, i, c2d_minf(0.5f - circle_distance(dx * dx + ady2, rad, inv2r), vs));
    }
}

/* Device-space rounded rectangle [L, R) x [T, B); rad is already clamped to half the shorter side. */
static void fill_rrect(const c2d_blitter_t *b, float L, float T, float R, float B, float rad)
{
    int j0, j1;
    if (!clip_rows(b, T, B, &j0, &j1)) {
        return;
    }
    c2d_row_t row;
    if (rad == 0 && is_integral(L) && is_integral(T) && is_integral(R) && is_integral(B)) {
        /* Pixel-aligned rectangles stay on the solid fill fast path. */
        for (int j = j0; j < j1; ++j) {
            c2d_row_begin(&row, b, j);
            c2d_row_run_q(&row, (int)L, (int)R, 255);
        }
        c2d_mark(b->canvas, L, T, R, B);
        return;
    }
    /* Straight rows use exact box-filter coverage; their edge columns are shared by every straight row. */
    int left_col = c2d_floor(L), right_col = c2d_floor(R);
    int full0 = c2d_ceil(L), full1 = right_col;
    float cov_left = left_col == right_col ? R - L : (float)(left_col + 1) - L, cov_right = R - right_col;
    float ccx_l = L + rad, ccx_r = R - rad, ccy_t = T + rad, ccy_b = B - rad;
    float inv2r = rad > 0 ? 0.5f / rad : 0;
    for (int j = j0; j < j1; ++j) {
        float yc = j + 0.5f, vy = overlap(j, T, B);
        c2d_row_begin(&row, b, j);
        if (rad > 0 && (yc < ccy_t || yc > ccy_b)) {
            float ady = yc < ccy_t ? ccy_t - yc : yc - ccy_b;
            rrect_corner_row(&row, ady, vy, ccx_l, ccx_r, rad, inv2r);
            c2d_row_flush(&row);
            continue;
        }
        if (left_col < full0 || left_col == right_col) {
            c2d_row_pixel(&row, left_col, cov_left * vy);
        }
        c2d_row_run(&row, full0, full1, vy);
        if (right_col >= full0 && right_col > left_col && cov_right > 0) {
            c2d_row_pixel(&row, right_col, cov_right * vy);
        }
        c2d_row_flush(&row);
    }
    c2d_mark(b->canvas, L, T, R, B);
}

typedef struct {
    float L, T, R, B, rad, inv2r;
} rbox_t;

static rbox_t make_rbox(float L, float T, float R, float B, float rad)
{
    rad = c2d_maxf(0, c2d_minf(rad, c2d_minf(R - L, B - T) * 0.5f));
    return (rbox_t) {
        .L = L, .T = T, .R = R, .B = B, .rad = rad, .inv2r = rad > 0 ? 0.5f / rad : 0,
    };
}

/* Approximate coverage of pixel (i, j) by a rounded box: exact on straight edges, distance-based at corners. */
static inline float rbox_coverage(const rbox_t *q, int i, int j)
{
    float px = i + 0.5f, py = j + 0.5f;
    if (q->rad > 0) {
        float kx = px < q->L + q->rad ? q->L + q->rad - px : px - (q->R - q->rad);
        float ky = py < q->T + q->rad ? q->T + q->rad - py : py - (q->B - q->rad);
        if (kx > 0 && ky > 0) {
            return clamp01(0.5f - circle_distance(kx * kx + ky * ky, q->rad, q->inv2r)) * overlap(j, q->T, q->B);
        }
    }
    return overlap(i, q->L, q->R) * overlap(j, q->T, q->B);
}

static void stroke_rrect(const c2d_blitter_t *b, float L, float T, float R, float B, float rad, float width)
{
    if (width * 2 >= c2d_minf(R - L, B - T)) {
        fill_rrect(b, L, T, R, B, rad);
        return;
    }
    if (rad == 0 && is_integral(L) && is_integral(T) && is_integral(R) && is_integral(B) && is_integral(width)) {
        fill_rrect(b, L, T, R, T + width, 0);
        fill_rrect(b, L, B - width, R, B, 0);
        fill_rrect(b, L, T + width, L + width, B - width, 0);
        fill_rrect(b, R - width, T + width, R, B - width, 0);
        return;
    }
    rbox_t outer = make_rbox(L, T, R, B, rad);
    rbox_t inner = make_rbox(L + width, T + width, R - width, B - width, c2d_maxf(0, outer.rad - width));
    int j0, j1;
    if (!clip_rows(b, T, B, &j0, &j1)) {
        return;
    }
    for (int j = j0; j < j1; ++j) {
        int lo = c2d_floor(L), hi = c2d_ceil(R) - 1, skip_lo = hi + 1, skip_hi = hi;
        if (j >= c2d_ceil(inner.T) && j + 1 <= c2d_floor(inner.B)) {
            /* Columns fully inside the inner box contribute nothing. */
            bool band = j >= inner.T + inner.rad && j + 1 <= inner.B - inner.rad;
            float inset = band ? 0 : inner.rad;
            skip_lo = c2d_ceil(inner.L + inset);
            skip_hi = c2d_floor(inner.R - inset) - 1;
        }
        clamp_columns(b, &lo, &hi);
        c2d_row_t row;
        c2d_row_begin(&row, b, j);
        for (int i = lo; i <= hi; ++i) {
            if (i == skip_lo && skip_lo <= skip_hi) {
                c2d_row_flush(&row);
                i = skip_hi;
                continue;
            }
            c2d_row_pixel(&row, i, rbox_coverage(&outer, i, j) - rbox_coverage(&inner, i, j));
        }
        c2d_row_flush(&row);
    }
    c2d_mark(b->canvas, L, T, R, B);
}

typedef struct {
    float sx, sy, ex, ey;     /* unit vectors of the start and end angles */
    float scx, scy, ecx, ecy; /* cap centers relative to the ring center */
    float half;
    bool wide;                /* sweep above 180 degrees: union instead of intersection of half-planes */
    canvas2d_cap_t cap;
} arc_limits_t;

static inline float cap_coverage(const arc_limits_t *arc, float qx, float qy, float ux, float uy)
{
    if (arc->cap == CANVAS2D_CAP_ROUND) {
        return arc->half + 0.5f - sqrtf(qx * qx + qy * qy);
    }
    /* Square cap: a width-sided square centered on the end point, aligned with the end angle. */
    float radial = fabsf(qx * ux + qy * uy), tangential = fabsf(qx * uy - qy * ux);
    return clamp01(arc->half + 0.5f - radial) * clamp01(arc->half + 0.5f - tangential);
}

static inline float arc_coverage(const arc_limits_t *arc, float dx, float dy)
{
    float d1 = arc->sx * dy - arc->sy * dx, d2 = dx * arc->ey - dy * arc->ex;
    float cov = (arc->wide ? c2d_maxf(d1, d2) : c2d_minf(d1, d2)) + 0.5f;
    if (cov >= 1.0f || arc->cap == CANVAS2D_CAP_BUTT) {
        return cov;
    }
    cov = c2d_maxf(cov, cap_coverage(arc, dx - arc->scx, dy - arc->scy, arc->sx, arc->sy));
    return c2d_maxf(cov, cap_coverage(arc, dx - arc->ecx, dy - arc->ecy, arc->ex, arc->ey));
}

/* Annulus [ri, ro] around (cx, cy); ri <= 0 fills the disc. Optional angular limits make it an arc. */
static void ring(const c2d_blitter_t *b, float cx, float cy, float ro, float ri, float peak, const arc_limits_t *arc)
{
    int j0, j1;
    if (!clip_rows(b, cy - ro - 0.5f, cy + ro + 0.5f, &j0, &j1)) {
        return;
    }
    float ro_out2 = (ro + 0.5f) * (ro + 0.5f), ro_in2 = ro > 0.5f ? (ro - 0.5f) * (ro - 0.5f) : 0, inv2ro = 0.5f / ro;
    bool hollow = ri > 0;
    float ri_out2 = ri > 0.5f ? (ri - 0.5f) * (ri - 0.5f) : 0, ri_in2 = (ri + 0.5f) * (ri + 0.5f);
    float inv2ri = hollow ? 0.5f / ri : 0;
    for (int j = j0; j < j1; ++j) {
        float dy = j + 0.5f - cy, dy2 = dy * dy;
        if (dy2 >= ro_out2) {
            continue;
        }
        int lo, hi;
        open_range(cx, sqrtf(ro_out2 - dy2), &lo, &hi);
        clamp_columns(b, &lo, &hi);
        int skip_lo = hi + 1, skip_hi = hi;
        bool solid = false;
        if (!hollow && !arc && ro_in2 > dy2) {
            float half = sqrtf(ro_in2 - dy2);
            closed_range(cx - half, cx + half, &skip_lo, &skip_hi);
            solid = true;
        } else if (hollow && ri_out2 > dy2) {
            float half = sqrtf(ri_out2 - dy2);
            closed_range(cx - half, cx + half, &skip_lo, &skip_hi);
        }
        /* Clamp the solid or hollow range to the clipped row so clipping never disables the fast path. */
        skip_lo = skip_lo < lo ? lo : skip_lo;
        skip_hi = skip_hi > hi ? hi : skip_hi;
        c2d_row_t row;
        c2d_row_begin(&row, b, j);
        for (int i = lo; i <= hi; ++i) {
            if (i == skip_lo && skip_lo <= skip_hi) {
                if (solid) {
                    c2d_row_run_q(&row, skip_lo, skip_hi + 1, c2d_quantize(b, peak));
                } else {
                    c2d_row_flush(&row);
                }
                i = skip_hi;
                continue;
            }
            float dx = i + 0.5f - cx, d2 = dx * dx + dy2;
            if (d2 >= ro_out2 || (hollow && d2 <= ri_out2)) {
                c2d_row_flush(&row);
                continue;
            }
            float cov = d2 <= ro_in2 ? 1.0f : 0.5f - circle_distance(d2, ro, inv2ro);
            if (hollow && d2 < ri_in2) {
                cov = c2d_minf(cov, 0.5f + circle_distance(d2, ri, inv2ri));
            }
            cov = c2d_minf(cov, peak);
            if (arc) {
                cov = c2d_minf(cov, arc_coverage(arc, dx, dy));
            }
            c2d_row_pixel(&row, i, cov);
        }
        c2d_row_flush(&row);
    }
    c2d_mark(b->canvas, cx - ro - 1, cy - ro - 1, cx + ro + 1, cy + ro + 1);
}

esp_err_t canvas2d_fill_rect(canvas2d_handle_t handle, float x, float y, float w, float h, const canvas2d_paint_t *paint)
{
    return canvas2d_fill_round_rect(handle, x, y, w, h, 0, paint);
}

esp_err_t canvas2d_fill_round_rect(canvas2d_handle_t handle, float x, float y, float w, float h, float radius,
                                   const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !finite2(x, y) || !finite2(w, h) || !isfinite(radius)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    if (!(w > 0) || !(h > 0)) {
        return ESP_OK;
    }
    if (!c2d_uniform(&handle->state)) {
        return outline_round_rect(handle, x, y, w, h, radius, 0, paint);
    }
    w = to_device_length(handle, w);
    h = to_device_length(handle, h);
    radius = to_device_length(handle, radius);
    if (!to_device(handle, &x, &y) || !c2d_in_range(x + w) || !c2d_in_range(y + h) ||
            !c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    fill_rrect(&b, x, y, x + w, y + h, c2d_maxf(0, c2d_minf(radius, c2d_minf(w, h) * 0.5f)));
    return ESP_OK;
}

esp_err_t canvas2d_stroke_round_rect(canvas2d_handle_t handle, float x, float y, float w, float h, float radius,
                                     const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !finite2(x, y) || !finite2(w, h) || !isfinite(radius)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    if (!(w > 0) || !(h > 0) || !(paint->width > 0)) {
        return ESP_OK;
    }
    if (!c2d_uniform(&handle->state)) {
        return outline_round_rect(handle, x, y, w, h, radius, paint->width, paint);
    }
    w = to_device_length(handle, w);
    h = to_device_length(handle, h);
    radius = to_device_length(handle, radius);
    float width = c2d_minf(to_device_length(handle, paint->width), C2D_COORD_MAX);
    if (!to_device(handle, &x, &y) || !c2d_in_range(x + w) || !c2d_in_range(y + h) ||
            !c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    stroke_rrect(&b, x, y, x + w, y + h, c2d_maxf(0, c2d_minf(radius, c2d_minf(w, h) * 0.5f)), width);
    return ESP_OK;
}

esp_err_t canvas2d_fill_circle(canvas2d_handle_t handle, float cx, float cy, float radius, const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !finite2(cx, cy) || !isfinite(radius)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    if (!(radius > 0)) {
        return ESP_OK;
    }
    if (!c2d_uniform(&handle->state)) {
        return outline_ring(handle, cx, cy, radius, 0, paint);
    }
    radius = to_device_length(handle, radius);
    if (radius <= C2D_COORD_MAX && to_device(handle, &cx, &cy) && c2d_blitter_init(&b, handle, paint)) {
        ring(&b, cx, cy, radius, 0, 1.0f, NULL);
    }
    return ESP_OK;
}

esp_err_t canvas2d_stroke_circle(canvas2d_handle_t handle, float cx, float cy, float radius, const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !finite2(cx, cy) || !isfinite(radius)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    if (!(radius > 0) || !(paint->width > 0)) {
        return ESP_OK;
    }
    if (!c2d_uniform(&handle->state)) {
        return outline_ring(handle, cx, cy, radius, radius - paint->width, paint);
    }
    radius = to_device_length(handle, radius);
    if (radius > C2D_COORD_MAX || !to_device(handle, &cx, &cy) || !c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    float width = c2d_minf(to_device_length(handle, paint->width), radius);
    ring(&b, cx, cy, radius, radius - width, c2d_minf(width, 1.0f), NULL);
    return ESP_OK;
}

esp_err_t canvas2d_arc(canvas2d_handle_t handle, float cx, float cy, float radius, float start_angle, float end_angle,
                       const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !finite2(cx, cy) || !isfinite(radius) || !finite2(start_angle, end_angle)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    if (!(radius > 0) || !(paint->width > 0)) {
        return ESP_OK;
    }
    float diff = end_angle - start_angle, sweep = C2D_TWO_PI;
    if (fabsf(diff) < C2D_TWO_PI) {
        sweep = fmodf(diff, C2D_TWO_PI);
        sweep = sweep < 0 ? sweep + C2D_TWO_PI : sweep;
        if (sweep == 0) {
            return ESP_OK;
        }
    }
    if (!c2d_uniform(&handle->state)) {
        return outline_arc_stroke(handle, cx, cy, radius, start_angle, sweep, paint);
    }
    radius = to_device_length(handle, radius);
    if (radius > C2D_COORD_MAX || !to_device(handle, &cx, &cy) || !c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    float width = to_device_length(handle, paint->width);
    float half = c2d_minf(width, 2.0f * radius) * 0.5f, peak = c2d_minf(width, 1.0f);
    if (sweep >= C2D_TWO_PI) {
        ring(&b, cx, cy, radius + half, radius - half, peak, NULL);
        return ESP_OK;
    }
    float start = fmodf(start_angle, C2D_TWO_PI), end = start + sweep;
    arc_limits_t arc = {
        .sx = cosf(start), .sy = sinf(start), .ex = cosf(end), .ey = sinf(end),
        .half = half, .wide = sweep > C2D_PI, .cap = paint->cap,
    };
    arc.scx = arc.sx * radius;
    arc.scy = arc.sy * radius;
    arc.ecx = arc.ex * radius;
    arc.ecy = arc.ey * radius;
    ring(&b, cx, cy, radius + half, radius - half, peak, &arc);
    return ESP_OK;
}

/* Segment distance field: linear distance across the body, caps resolved only beyond the endpoints. */
esp_err_t canvas2d_line(canvas2d_handle_t handle, float x0, float y0, float x1, float y1, const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !finite2(x0, y0) || !finite2(x1, y1)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_blitter_t b;
    if (!(paint->width > 0)) {
        return ESP_OK;
    }
    if (!c2d_uniform(&handle->state)) {
        return outline_line(handle, x0, y0, x1, y1, paint);
    }
    if (!to_device(handle, &x0, &y0) || !to_device(handle, &x1, &y1)) {
        return ESP_OK;
    }
    float width = to_device_length(handle, paint->width);
    float bx = x1 - x0, by = y1 - y0, len = sqrtf(bx * bx + by * by);
    canvas2d_cap_t cap = paint->cap;
    if (len < EPSILON && cap == CANVAS2D_CAP_BUTT) {
        return ESP_OK;
    }
    if (!c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    float half = c2d_minf(width, C2D_COORD_MAX) * 0.5f, reach = half + 0.5f, peak = c2d_minf(width, 1.0f);
    float ux = len >= EPSILON ? bx / len : 1.0f, uy = len >= EPSILON ? by / len : 0.0f;
    /* Round caps stay within reach of the endpoints; square caps extend the segment by half the width. */
    float ext = cap == CANVAS2D_CAP_SQUARE ? half : 0;
    float top = c2d_minf(y0, y1) - reach - ext, bottom = c2d_maxf(y0, y1) + reach + ext;
    float left = c2d_minf(x0, x1) - reach - ext, right = c2d_maxf(x0, x1) + reach + ext;
    int j0, j1;
    if (!clip_rows(&b, top, bottom, &j0, &j1)) {
        return ESP_OK;
    }
    bool steep = fabsf(uy) > EPSILON;
    float inv_uy = steep ? 1.0f / uy : 0.0f;
    for (int j = j0; j < j1; ++j) {
        float py = j + 0.5f - y0, lo = left, hi = right;
        if (steep) {
            /* Pixels whose perpendicular distance from the infinite line is below reach. */
            float a = (ux * py - reach) * inv_uy + x0, c = (ux * py + reach) * inv_uy + x0;
            lo = c2d_maxf(lo, c2d_minf(a, c));
            hi = c2d_minf(hi, c2d_maxf(a, c));
        } else if (fabsf(py) >= reach) {
            continue;
        }
        int ilo = c2d_floor(lo - 0.5f) + 1, ihi = c2d_ceil(hi - 0.5f) - 1;
        clamp_columns(&b, &ilo, &ihi);
        c2d_row_t row;
        c2d_row_begin(&row, &b, j);
        float px = ilo + 0.5f - x0;
        float t = px * ux + py * uy, n = ux * py - uy * px;
        for (int i = ilo; i <= ihi; ++i, t += ux, n -= uy) {
            float cov;
            if (cap == CANVAS2D_CAP_ROUND) {
                float d = fabsf(n);
                if (t < 0 || t > len) {
                    float e = t < 0 ? 0 : len, dx = (i + 0.5f - x0) - e * ux, dy = py - e * uy;
                    d = sqrtf(dx * dx + dy * dy);
                }
                cov = reach - d;
            } else {
                cov = c2d_minf(reach - fabsf(n), c2d_minf(t, len - t) + ext + 0.5f);
            }
            c2d_row_pixel(&row, i, c2d_minf(cov, peak));
        }
        c2d_row_flush(&row);
    }
    c2d_mark(handle, left, top, right, bottom);
    return ESP_OK;
}

static bool is_convex(const float *xy, int n, float *area2)
{
    float sign = 0;
    int flips = 0;
    float prev_dx = 0;
    *area2 = 0;
    for (int k = 0; k < n; ++k) {
        const float *a = xy + k * 2, *p = xy + ((k + 1) % n) * 2, *q = xy + ((k + 2) % n) * 2;
        float cross = (p[0] - a[0]) * (q[1] - p[1]) - (p[1] - a[1]) * (q[0] - p[0]);
        if (fabsf(cross) > EPSILON) {
            if (sign != 0 && (cross > 0) != (sign > 0)) {
                return false;
            }
            sign = cross;
        }
        /* A simple convex outline changes horizontal direction exactly twice. */
        float dx = p[0] - a[0];
        if (dx != 0) {
            if (prev_dx != 0 && (dx > 0) != (prev_dx > 0)) {
                flips++;
            }
            prev_dx = dx;
        }
        *area2 += a[0] * p[1] - p[0] * a[1];
    }
    for (int k = 0; k < n && prev_dx != 0; ++k) {
        float dx = xy[((k + 1) % n) * 2] - xy[k * 2];
        if (dx != 0) {
            flips += (dx > 0) != (prev_dx > 0);
            break;
        }
    }
    return flips <= 2;
}

/* Convex polygon via normalized edge functions; interior rows collapse to one run. */
bool c2d_fill_convex(const c2d_blitter_t *b, const float *xy, int n)
{
    float area2;
    if (n < 3 || n > C2D_CONVEX_MAX_POINTS || !is_convex(xy, n, &area2)) {
        return false;
    }
    if (fabsf(area2) < EPSILON) {
        return true;
    }
    float top = xy[1], bottom = xy[1], left = xy[0], right = xy[0];
    for (int k = 1; k < n; ++k) {
        left = c2d_minf(left, xy[k * 2]);
        right = c2d_maxf(right, xy[k * 2]);
        top = c2d_minf(top, xy[k * 2 + 1]);
        bottom = c2d_maxf(bottom, xy[k * 2 + 1]);
    }
    float sign = area2 > 0 ? 1.0f : -1.0f;
    float ea[C2D_CONVEX_MAX_POINTS], eb[C2D_CONVEX_MAX_POINTS], ec[C2D_CONVEX_MAX_POINTS];
    int edges = 0;
    for (int k = 0; k < n; ++k) {
        const float *a = xy + k * 2, *p = xy + ((k + 1) % n) * 2;
        float dx = p[0] - a[0], dy = p[1] - a[1], len = sqrtf(dx * dx + dy * dy);
        if (len < EPSILON) {
            continue;
        }
        float scale = sign / len;
        ea[edges] = -dy * scale;
        eb[edges] = dx * scale;
        ec[edges] = (dy * a[0] - dx * a[1]) * scale;
        edges++;
    }
    int j0, j1;
    if (!clip_rows(b, top - 0.5f, bottom + 0.5f, &j0, &j1)) {
        return true;
    }
    for (int j = j0; j < j1; ++j) {
        float yc = j + 0.5f, c[C2D_CONVEX_MAX_POINTS];
        float cover_lo = left - 1, cover_hi = right + 1, full_lo = left - 1, full_hi = right + 1;
        bool any = true, full = true;
        for (int k = 0; k < edges; ++k) {
            c[k] = eb[k] * yc + ec[k];
            if (fabsf(ea[k]) > EPSILON) {
                float inv = 1.0f / ea[k], xa = (-0.5f - c[k]) * inv, xf = (0.5f - c[k]) * inv;
                if (ea[k] > 0) {
                    cover_lo = c2d_maxf(cover_lo, xa);
                    full_lo = c2d_maxf(full_lo, xf);
                } else {
                    cover_hi = c2d_minf(cover_hi, xa);
                    full_hi = c2d_minf(full_hi, xf);
                }
            } else {
                any = any && c[k] > -0.5f;
                full = full && c[k] >= 0.5f;
            }
        }
        if (!any || cover_lo >= cover_hi) {
            continue;
        }
        int lo = c2d_floor(cover_lo - 0.5f) + 1, hi = c2d_ceil(cover_hi - 0.5f) - 1, mlo = hi + 1, mhi = hi;
        if (full && full_lo <= full_hi) {
            mlo = c2d_ceil(full_lo - 0.5f);
            mhi = c2d_floor(full_hi - 0.5f);
        }
        clamp_columns(b, &lo, &hi);
        mlo = mlo < lo ? lo : mlo;
        mhi = mhi > hi ? hi : mhi;
        c2d_row_t row;
        c2d_row_begin(&row, b, j);
        for (int i = lo; i <= hi; ++i) {
            if (i == mlo && mlo <= mhi) {
                c2d_row_run_q(&row, mlo, mhi + 1, 255);
                i = mhi;
                continue;
            }
            float xc = i + 0.5f, e = 1.0f;
            for (int k = 0; k < edges; ++k) {
                e = c2d_minf(e, ea[k] * xc + c[k]);
            }
            c2d_row_pixel(&row, i, e + 0.5f);
        }
        c2d_row_flush(&row);
    }
    c2d_mark(b->canvas, left - 1, top - 1, right + 1, bottom + 1);
    return true;
}
