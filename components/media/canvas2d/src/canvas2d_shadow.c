/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

#include <string.h>

/*
 * Rounded-rectangle shadow after Evan Wallace's closed form: the blur is integrated exactly along x with erf and
 * sampled along y, where each sample sees the rectangle's horizontal extent at that height.
 */
#define SHADOW_SAMPLES 4
#define SHADOW_REACH 3.0f /* standard deviations beyond which the Gaussian is negligible */
#define SHADOW_MIN_BLUR 0.5f

#define ERF_STEPS_PER_UNIT 32
#define ERF_TABLE_SIZE 129 /* erf(4) differs from 1 by less than 2e-8 */

/* erf(i / ERF_STEPS_PER_UNIT); linear interpolation between entries stays within 1.2e-4. */
static const float s_erf[ERF_TABLE_SIZE] = {
    0.000000f, 0.035250f, 0.070432f, 0.105476f, 0.140316f, 0.174885f, 0.209118f, 0.242952f,
    0.276326f, 0.309184f, 0.341469f, 0.373129f, 0.404117f, 0.434387f, 0.463898f, 0.492613f,
    0.520500f, 0.547528f, 0.573674f, 0.598917f, 0.623241f, 0.646633f, 0.669085f, 0.690592f,
    0.711156f, 0.730777f, 0.749464f, 0.767226f, 0.784075f, 0.800028f, 0.815102f, 0.829319f,
    0.842701f, 0.855272f, 0.867058f, 0.878088f, 0.888388f, 0.897990f, 0.906922f, 0.915215f,
    0.922900f, 0.930008f, 0.936569f, 0.942613f, 0.948170f, 0.953270f, 0.957941f, 0.962210f,
    0.966105f, 0.969652f, 0.972875f, 0.975798f, 0.978444f, 0.980834f, 0.982990f, 0.984929f,
    0.986672f, 0.988233f, 0.989631f, 0.990878f, 0.991990f, 0.992979f, 0.993857f, 0.994635f,
    0.995322f, 0.995929f, 0.996464f, 0.996934f, 0.997346f, 0.997707f, 0.998023f, 0.998298f,
    0.998537f, 0.998745f, 0.998926f, 0.999082f, 0.999217f, 0.999333f, 0.999433f, 0.999519f,
    0.999593f, 0.999656f, 0.999710f, 0.999756f, 0.999795f, 0.999828f, 0.999856f, 0.999879f,
    0.999899f, 0.999916f, 0.999930f, 0.999942f, 0.999952f, 0.999960f, 0.999967f, 0.999973f,
    0.999978f, 0.999982f, 0.999985f, 0.999988f, 0.999990f, 0.999992f, 0.999993f, 0.999995f,
    0.999996f, 0.999997f, 0.999997f, 0.999998f, 0.999998f, 0.999999f, 0.999999f, 0.999999f,
    0.999999f, 0.999999f, 1.000000f, 1.000000f, 1.000000f, 1.000000f, 1.000000f, 1.000000f,
    1.000000f, 1.000000f, 1.000000f, 1.000000f, 1.000000f, 1.000000f, 1.000000f, 1.000000f,
    1.000000f,
};

static inline float erf_approx(float x)
{
    float a = (x < 0 ? -x : x) * ERF_STEPS_PER_UNIT;
    float r = 1.0f;
    if (a < (float)(ERF_TABLE_SIZE - 1)) {
        int i = (int)a;
        r = s_erf[i] + (s_erf[i + 1] - s_erf[i]) * (a - (float)i);
    }
    return x < 0 ? -r : r;
}

static inline float band(float px, float half, float k)
{
    return 0.5f * (erf_approx((px + half) * k) - erf_approx((px - half) * k));
}

typedef struct {
    float half[SHADOW_SAMPLES];
    float weight[SHADOW_SAMPLES];
    float total, min_half, max_half;
    bool straight;
} shadow_row_t;

static void shadow_row(shadow_row_t *row, float py, float hw, float hh, float radius, float sigma)
{
    float reach = SHADOW_REACH * sigma, low = py - hh, high = py + hh;
    float start = c2d_maxf(low, c2d_minf(high, -reach)), end = c2d_maxf(low, c2d_minf(high, reach));
    float step = (end - start) / SHADOW_SAMPLES, norm = step / (sqrtf(2.0f * 3.14159265f) * sigma);
    row->total = 0;
    row->min_half = hw;
    row->max_half = 0;
    row->straight = true;
    for (int i = 0; i < SHADOW_SAMPLES; ++i) {
        float sy = start + step * ((float)i + 0.5f), dy = py - sy;
        float delta = c2d_minf(hh - radius - (dy < 0 ? -dy : dy), 0.0f);
        float half = hw - radius + sqrtf(c2d_maxf(0.0f, radius * radius - delta * delta));
        row->half[i] = half;
        row->weight[i] = expf(-sy * sy / (2.0f * sigma * sigma)) * norm;
        row->total += row->weight[i];
        row->min_half = c2d_minf(row->min_half, half);
        row->max_half = c2d_maxf(row->max_half, half);
        row->straight = row->straight && half >= hw;
    }
}

esp_err_t canvas2d_fill_shadow(canvas2d_handle_t handle, float x, float y, float w, float h, float radius, float blur,
                               const canvas2d_paint_t *paint)
{
    if (!handle || !paint || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || !isfinite(radius) ||
            !isfinite(blur)) {
        return ESP_ERR_INVALID_ARG;
    }
    const c2d_state_t *s = &handle->state;
    if (!c2d_uniform(s)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!(w > 0) || !(h > 0)) {
        return ESP_OK;
    }
    float scale = s->m.a;
    if (!(blur * scale >= SHADOW_MIN_BLUR)) {
        return canvas2d_fill_round_rect(handle, x, y, w, h, radius, paint);
    }
    c2d_blitter_t b;
    if (!c2d_blitter_init(&b, handle, paint)) {
        return ESP_OK;
    }
    b.dither = handle->format == CANVAS2D_FORMAT_RGB565;
    float hw = w * scale * 0.5f, hh = h * scale * 0.5f;
    float cx = x * scale + hw + s->m.e, cy = y * scale + hh + s->m.f;
    blur *= scale;
    radius = c2d_maxf(0.0f, c2d_minf(radius * scale, c2d_minf(hw, hh)));
    float sigma = blur * 0.5f, reach = SHADOW_REACH * sigma, k = sqrtf(0.5f) / sigma;
    float x0 = cx - hw - reach, x1 = cx + hw + reach, y0 = cy - hh - reach, y1 = cy + hh + reach;
    if (!c2d_in_range(x0) || !c2d_in_range(x1) || !c2d_in_range(y0) || !c2d_in_range(y1)) {
        return ESP_OK;
    }
    int left = c2d_clampi(c2d_floor(x0), s->clip_x0, s->clip_x1), right = c2d_clampi(c2d_ceil(x1), s->clip_x0, s->clip_x1);
    int top = c2d_clampi(c2d_floor(y0), s->clip_y0, s->clip_y1), bottom = c2d_clampi(c2d_ceil(y1), s->clip_y0, s->clip_y1);
    if (left >= right || top >= bottom) {
        return ESP_OK;
    }
    /* Rows clear of the corners share one horizontal profile; cache it in the row scratch. */
    float *profile = handle->cells;
    for (int px = left; px < right; ++px) {
        profile[px - left] = band((float)px + 0.5f - cx, hw, k);
    }
    for (int py = top; py < bottom; ++py) {
        shadow_row_t r;
        shadow_row(&r, (float)py + 0.5f - cy, hw, hh, radius, sigma);
        if (r.total <= 0) {
            continue;
        }
        /* Columns this far inside every sample's extent see the full row weight. */
        float inner = r.min_half - reach;
        int in0 = right, in1 = right;
        if (inner > 0) {
            in0 = c2d_clampi(c2d_ceil(cx - inner - 0.5f), left, right);
            in1 = c2d_clampi(c2d_floor(cx + inner - 0.5f) + 1, in0, right);
        }
        float outer = r.max_half + reach;
        int out0 = c2d_clampi(c2d_floor(cx - outer), left, right), out1 = c2d_clampi(c2d_ceil(cx + outer), left, right);
        c2d_row_t row;
        c2d_row_begin(&row, &b, py);
        for (int px = out0; px < out1; ++px) {
            if (px == in0 && in0 < in1) {
                c2d_row_run(&row, in0, in1, r.total);
                px = in1 - 1;
                continue;
            }
            float coverage;
            if (r.straight) {
                coverage = r.total * profile[px - left];
            } else {
                float fx = (float)px + 0.5f - cx;
                coverage = 0;
                for (int i = 0; i < SHADOW_SAMPLES; ++i) {
                    coverage += r.weight[i] * band(fx, r.half[i], k);
                }
            }
            c2d_row_pixel(&row, px, coverage);
        }
        c2d_row_flush(&row);
    }
    /* The rasterizer expects its cells zeroed between rows. */
    memset(profile, 0, (size_t)(right - left) * sizeof(*profile));
    c2d_mark(handle, (float)left, (float)top, (float)right, (float)bottom);
    return ESP_OK;
}
