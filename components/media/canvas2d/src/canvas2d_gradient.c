/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_priv.h"

#include <string.h>

static bool valid_stops(const canvas2d_stop_t *stops, size_t count)
{
    if (!stops || count < 1 || count > CANVAS2D_GRADIENT_MAX_STOPS) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        float offset = stops[i].offset;
        if (!isfinite(offset) || offset < 0 || offset > 1.0f || (i && offset < stops[i - 1].offset)) {
            return false;
        }
    }
    return true;
}

/* Interpolate premultiplied channels so transparent stops do not darken their neighbours. */
static canvas2d_color_t mix(canvas2d_color_t a, canvas2d_color_t b, float t)
{
    float wa = (1.0f - t) * a.a, wb = t * b.a, alpha = wa + wb;
    if (alpha <= 0) {
        return (canvas2d_color_t) {
            0
        };
    }
    float inv = 1.0f / alpha;
    return (canvas2d_color_t) {
        .r = (uint8_t)((a.r * wa + b.r * wb) * inv + 0.5f),
        .g = (uint8_t)((a.g * wa + b.g * wb) * inv + 0.5f),
        .b = (uint8_t)((a.b * wa + b.b * wb) * inv + 0.5f),
        .a = (uint8_t)(alpha + 0.5f),
    };
}

static void build_lut(canvas2d_gradient_t *g, const canvas2d_stop_t *stops, size_t count)
{
    size_t next = 0;
    for (int i = 0; i < CANVAS2D_GRADIENT_LUT_SIZE; ++i) {
        float t = (float)i / (CANVAS2D_GRADIENT_LUT_SIZE - 1);
        while (next < count && stops[next].offset <= t) {
            next++;
        }
        if (next == 0) {
            g->lut[i] = stops[0].color;
        } else if (next == count) {
            g->lut[i] = stops[count - 1].color;
        } else {
            const canvas2d_stop_t *lo = &stops[next - 1], *hi = &stops[next];
            float span = hi->offset - lo->offset;
            g->lut[i] = span > 0 ? mix(lo->color, hi->color, (t - lo->offset) / span) : hi->color;
        }
    }
}

esp_err_t canvas2d_gradient_init_linear(canvas2d_gradient_t *gradient, float x0, float y0, float x1, float y1,
                                        const canvas2d_stop_t *stops, size_t count)
{
    float dx = x1 - x0, dy = y1 - y0;
    if (!gradient || !valid_stops(stops, count) || !isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1) ||
            !(dx * dx + dy * dy > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(gradient, 0, sizeof(*gradient));
    gradient->kind = CANVAS2D_GRADIENT_LINEAR;
    gradient->x0 = x0;
    gradient->y0 = y0;
    gradient->x1 = x1;
    gradient->y1 = y1;
    build_lut(gradient, stops, count);
    return ESP_OK;
}

esp_err_t canvas2d_gradient_init_radial(canvas2d_gradient_t *gradient, float cx, float cy, float radius,
                                        const canvas2d_stop_t *stops, size_t count)
{
    if (!gradient || !valid_stops(stops, count) || !isfinite(cx) || !isfinite(cy) || !isfinite(radius) || !(radius > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(gradient, 0, sizeof(*gradient));
    gradient->kind = CANVAS2D_GRADIENT_RADIAL;
    gradient->x0 = cx;
    gradient->y0 = cy;
    gradient->radius = radius;
    build_lut(gradient, stops, count);
    return ESP_OK;
}
