/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

#include <stdlib.h>
#include "canvas2d_path.h"
#include <string.h>

#define C2D_MAX_DIMENSION 32767
#define QUARTER_TURN_RAD 1.5707963267948966
/* Angles this close to a quarter-turn multiple, in quarter turns, are treated as exact. */
#define QUARTER_TURN_EPSILON 1e-6

static void reset_state(canvas2d_handle_t c)
{
    c->state = (c2d_state_t) {
        .m = {.a = 1.0f, .d = 1.0f}, .clip_x1 = c->width, .clip_y1 = c->height,
    };
    c->depth = 0;
}

esp_err_t canvas2d_create(const canvas2d_config_t *config, canvas2d_handle_t *ret_handle)
{
    if (!config || !ret_handle || !config->pixels || config->width < 1 || config->height < 1 ||
            config->width > C2D_MAX_DIMENSION || config->height > C2D_MAX_DIMENSION ||
            config->format < CANVAS2D_FORMAT_RGB565 || config->format > CANVAS2D_FORMAT_ARGB8888) {
        return ESP_ERR_INVALID_ARG;
    }
    int bpp = config->format == CANVAS2D_FORMAT_RGB565 ? 2 : config->format == CANVAS2D_FORMAT_BGR888 ? 3 : 4;
    if (config->stride < (size_t)config->width * bpp) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    canvas2d_handle_t c = calloc(1, sizeof(*c));
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    c->mask = malloc((size_t)config->width);
    c->cells = calloc((size_t)config->width + 2, sizeof(*c->cells));
    if (!c->mask || !c->cells) {
        canvas2d_delete(c);
        return ESP_ERR_NO_MEM;
    }
    c->pixels = config->pixels;
    c->width = config->width;
    c->height = config->height;
    c->bpp = bpp;
    c->stride = config->stride;
    c->format = config->format;
    c->dirty_cb = config->dirty_cb;
    c->dirty_ctx = config->dirty_ctx;
    c->accel_copy = config->accel_copy;
    c->accel_ctx = config->accel_ctx;
    reset_state(c);
    *ret_handle = c;
    return ESP_OK;
}

void canvas2d_delete(canvas2d_handle_t handle)
{
    if (!handle) {
        return;
    }
    free(handle->mask);
    free(handle->cells);
    free(handle->edges);
    free(handle->active);
    free(handle->vertices);
    free(handle);
}

esp_err_t canvas2d_begin(canvas2d_handle_t handle, uint8_t *pixels)
{
    if (!handle || !pixels) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->pixels = pixels;
    reset_state(handle);
    return ESP_OK;
}

esp_err_t canvas2d_save(canvas2d_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->depth >= CANVAS2D_STATE_DEPTH) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->stack[handle->depth++] = handle->state;
    return ESP_OK;
}

esp_err_t canvas2d_restore(canvas2d_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->depth == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->state = handle->stack[--handle->depth];
    return ESP_OK;
}

/* Accept a new transform only while it stays invertible, bounded and inside the coordinate range. */
static esp_err_t set_transform(canvas2d_handle_t handle, const canvas2d_affine_t *m)
{
    float det = m->a * m->d - m->b * m->c;
    if (!isfinite(det) ||
            !(fabsf(m->a) <= CANVAS2D_SCALE_MAX && fabsf(m->b) <= CANVAS2D_SCALE_MAX && fabsf(m->c) <= CANVAS2D_SCALE_MAX &&
              fabsf(m->d) <= CANVAS2D_SCALE_MAX) || !(fabsf(det) >= CANVAS2D_SCALE_MIN * CANVAS2D_SCALE_MIN) ||
            !c2d_in_range(m->e) || !c2d_in_range(m->f)) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->state.m = *m;
    return ESP_OK;
}

esp_err_t canvas2d_translate(canvas2d_handle_t handle, float dx, float dy)
{
    if (!handle || !isfinite(dx) || !isfinite(dy)) {
        return ESP_ERR_INVALID_ARG;
    }
    canvas2d_affine_t m = handle->state.m;
    m.e = c2d_map_x(&handle->state, dx, dy);
    m.f = c2d_map_y(&handle->state, dx, dy);
    return set_transform(handle, &m);
}

esp_err_t canvas2d_scale(canvas2d_handle_t handle, float sx, float sy)
{
    if (!handle || !isfinite(sx) || !isfinite(sy) || sx == 0 || sy == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    canvas2d_affine_t m = handle->state.m;
    m.a *= sx;
    m.b *= sx;
    m.c *= sy;
    m.d *= sy;
    return set_transform(handle, &m);
}

esp_err_t canvas2d_rotate(canvas2d_handle_t handle, float radians)
{
    if (!handle || !isfinite(radians)) {
        return ESP_ERR_INVALID_ARG;
    }
    /* Quarter turns use exact cosines so that they keep rectangles axis-aligned. */
    double quarters = (double)radians / QUARTER_TURN_RAD, whole = nearbyint(quarters), cs, sn;
    if (fabs(quarters - whole) < QUARTER_TURN_EPSILON) {
        static const float s_cos[] = {1, 0, -1, 0};
        int quarter = (int)(fmod(whole, 4.0) + 4.0) % 4;
        cs = s_cos[quarter];
        sn = s_cos[(quarter + 3) % 4];
    } else {
        cs = cos((double)radians);
        sn = sin((double)radians);
    }
    return canvas2d_transform(handle, &(canvas2d_affine_t) {
        .a = (float)cs, .b = (float)sn, .c = (float) - sn, .d = (float)cs,
    });
}

esp_err_t canvas2d_transform(canvas2d_handle_t handle, const canvas2d_affine_t *m)
{
    if (!handle || !m) {
        return ESP_ERR_INVALID_ARG;
    }
    const canvas2d_affine_t *o = &handle->state.m;
    canvas2d_affine_t r = {
        .a = o->a * m->a + o->c * m->b, .b = o->b * m->a + o->d * m->b,
        .c = o->a * m->c + o->c * m->d, .d = o->b * m->c + o->d * m->d,
        .e = o->a * m->e + o->c * m->f + o->e, .f = o->b * m->e + o->d * m->f + o->f,
    };
    return set_transform(handle, &r);
}

esp_err_t canvas2d_set_transform(canvas2d_handle_t handle, const canvas2d_affine_t *m)
{
    return handle && m ? set_transform(handle, m) : ESP_ERR_INVALID_ARG;
}

esp_err_t canvas2d_get_transform(canvas2d_handle_t handle, canvas2d_affine_t *m)
{
    if (!handle || !m) {
        return ESP_ERR_INVALID_ARG;
    }
    *m = handle->state.m;
    return ESP_OK;
}

float c2d_stretch(const c2d_state_t *s)
{
    const canvas2d_affine_t *m = &s->m;
    float t = m->a * m->a + m->b * m->b + m->c * m->c + m->d * m->d, det = m->a * m->d - m->b * m->c;
    return sqrtf(0.5f * (t + sqrtf(c2d_maxf(0, t * t - 4.0f * det * det))));
}

int c2d_arc_segments(float radius, float sweep, int limit)
{
    float step = radius > CANVAS2D_PATH_TOLERANCE ? 2.0f * acosf(1.0f - CANVAS2D_PATH_TOLERANCE / radius) : C2D_TWO_PI;
    /* Huge radii round the step to zero; the segment limit then applies. */
    float n = step > 0 ? ceilf(fabsf(sweep) / step) : (float)limit;
    return !(n >= 1) ? 1 : n > limit ? limit : (int)n;
}

static int round_clamped(float v, int lo, int hi)
{
    v = c2d_maxf((float)lo, c2d_minf((float)hi, v));
    return c2d_floor(v + 0.5f);
}

esp_err_t canvas2d_clip(canvas2d_handle_t handle, float x, float y, float w, float h)
{
    if (!handle || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || w < 0 || h < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_state_t *s = &handle->state;
    const canvas2d_affine_t *m = &s->m;
    bool swapped = m->a == 0 && m->d == 0;
    if (!c2d_axis_aligned(s) && !swapped) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    /* Opposite corners span the box under scales, flips and quarter turns. Double precision keeps
     * x + w exact enough for any float input before rounding to the grid. */
    double far_x = (double)x + w, far_y = (double)y + h;
    double left = x * (double)m->a + y * (double)m->c + m->e, top = x * (double)m->b + y * (double)m->d + m->f;
    double right = far_x * m->a + far_y * m->c + m->e, bottom = far_x * m->b + far_y * m->d + m->f;
    int x0 = round_clamped((float)fmin(left, right), 0, handle->width);
    int y0 = round_clamped((float)fmin(top, bottom), 0, handle->height);
    int x1 = round_clamped((float)fmax(left, right), 0, handle->width);
    int y1 = round_clamped((float)fmax(top, bottom), 0, handle->height);
    s->clip_x0 = x0 > s->clip_x0 ? x0 : s->clip_x0;
    s->clip_y0 = y0 > s->clip_y0 ? y0 : s->clip_y0;
    s->clip_x1 = x1 < s->clip_x1 ? x1 : s->clip_x1;
    s->clip_y1 = y1 < s->clip_y1 ? y1 : s->clip_y1;
    if (s->clip_x1 < s->clip_x0) {
        s->clip_x1 = s->clip_x0;
    }
    if (s->clip_y1 < s->clip_y0) {
        s->clip_y1 = s->clip_y0;
    }
    return ESP_OK;
}

esp_err_t canvas2d_clear_rect(canvas2d_handle_t handle, float x, float y, float w, float h, canvas2d_color_t color)
{
    if (!handle || !isfinite(w) || !isfinite(h)) {
        return ESP_ERR_INVALID_ARG;
    }
    c2d_state_t saved = handle->state;
    esp_err_t err = canvas2d_clip(handle, w < 0 ? x + w : x, h < 0 ? y + h : y, fabsf(w), fabsf(h));
    if (err == ESP_OK) {
        canvas2d_clear(handle, color);
    }
    handle->state = saved;
    return err;
}

void c2d_mark(canvas2d_handle_t c, float x0, float y0, float x1, float y1)
{
    const c2d_state_t *s = &c->state;
    if (!c->dirty_cb || !(x0 < x1) || !(y0 < y1)) {
        return;
    }
    int l = c2d_clampi(c2d_floor(c2d_maxf(x0, (float)s->clip_x0)), s->clip_x0, s->clip_x1);
    int t = c2d_clampi(c2d_floor(c2d_maxf(y0, (float)s->clip_y0)), s->clip_y0, s->clip_y1);
    int r = c2d_clampi(c2d_ceil(c2d_minf(x1, (float)s->clip_x1)), s->clip_x0, s->clip_x1);
    int b = c2d_clampi(c2d_ceil(c2d_minf(y1, (float)s->clip_y1)), s->clip_y0, s->clip_y1);
    if (l < r && t < b) {
        c->dirty_cb(c->dirty_ctx, l, t, r - l, b - t);
    }
}
