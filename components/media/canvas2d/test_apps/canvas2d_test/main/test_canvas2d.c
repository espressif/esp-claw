/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d.h"
#include "canvas2d_image.h"
#include "canvas2d_mesh.h"
#include "canvas2d_path.h"
#include "canvas2d_text.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_test_runner.h"
#include "unity.h"

#define W 64
#define H 64
#define PI_F 3.14159265f
#define RAD(deg) ((float)(deg) * PI_F / 180.0f)
#define FONT_PATH_MAX 64

extern const uint8_t test_font_ttf_start[] asm("_binary_test_font_ttf_start");
extern const uint8_t test_font_ttf_end[] asm("_binary_test_font_ttf_end");

typedef struct {
    int x0, y0, x1, y1;
} box_t;

typedef struct {
    uint8_t pixels[W * H * 3];
    canvas2d_handle_t canvas;
    box_t dirty;
} target_t;

static void on_dirty(void *ctx, int x, int y, int w, int h)
{
    box_t *d = ctx;
    TEST_ASSERT(w > 0 && h > 0 && x >= 0 && y >= 0 && x + w <= W && y + h <= H);
    d->x0 = x < d->x0 ? x : d->x0;
    d->y0 = y < d->y0 ? y : d->y0;
    d->x1 = x + w > d->x1 ? x + w : d->x1;
    d->y1 = y + h > d->y1 ? y + h : d->y1;
}

static void target_init(target_t *t, canvas2d_format_t format)
{
    memset(t, 0, sizeof(*t));
    t->dirty = (box_t) {
        W, H, 0, 0
    };
    canvas2d_config_t config = {
        .pixels = t->pixels, .width = W, .height = H, .stride = W * (format == CANVAS2D_FORMAT_RGB565 ? 2 : 3),
        .format = format, .dirty_cb = on_dirty, .dirty_ctx = &t->dirty,
    };
    TEST_ASSERT(canvas2d_create(&config, &t->canvas) == ESP_OK);
}

static void target_clear(target_t *t)
{
    memset(t->pixels, 0, sizeof(t->pixels));
    t->dirty = (box_t) {
        W, H, 0, 0
    };
    TEST_ASSERT(canvas2d_begin(t->canvas, t->pixels) == ESP_OK);
}

/* Green channel of a BGR888 target: white paint on black reads back as coverage. */
static int cov(const target_t *t, int x, int y)
{
    return t->pixels[(y * W + x) * 3 + 1];
}

static double coverage_sum(const target_t *t)
{
    double sum = 0;
    for (int i = 0; i < W * H; ++i) {
        sum += t->pixels[i * 3 + 1];
    }
    return sum / 255.0;
}

/* Every changed pixel must lie inside the reported dirty box. */
static void assert_dirty_covers(const target_t *t)
{
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const uint8_t *p = &t->pixels[(y * W + x) * 3];
            if (p[0] || p[1] || p[2]) {
                TEST_ASSERT(x >= t->dirty.x0 && x < t->dirty.x1 && y >= t->dirty.y0 && y < t->dirty.y1);
            }
        }
    }
}

static void assert_near(double value, double expected, double tolerance)
{
    char message[64];
    snprintf(message, sizeof(message), "value %.3f expected %.3f +- %.3f", value, expected, tolerance);
    TEST_ASSERT_MESSAGE(fabs(value - expected) <= tolerance, message);
}

static void test_area(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 3.25f, 4.5f, 20.5f, 10.25f, &paint));
    assert_near(coverage_sum(t), 20.5 * 10.25, 0.5);
    TEST_ASSERT(cov(t, 3, 10) == 191 && cov(t, 10, 4) == 128 && cov(t, 10, 10) == 255);
    assert_dirty_covers(t);

    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(t->canvas, 31.3f, 30.7f, 17.0f, &paint));
    assert_near(coverage_sum(t), PI_F * 17 * 17, 2.0);
    assert_dirty_covers(t);

    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_round_rect(t->canvas, 5.5f, 6.25f, 40.0f, 30.0f, 8.0f, &paint));
    assert_near(coverage_sum(t), 40.0 * 30.0 - (4 - PI_F) * 64, 2.0);

    const float triangle[] = {4.2f, 3.7f, 58.9f, 20.1f, 17.3f, 60.4f};
    double area = fabs((58.9 - 4.2) * (60.4 - 3.7) - (17.3 - 4.2) * (20.1 - 3.7)) / 2;
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, triangle, 3, &paint) == ESP_OK);
    assert_near(coverage_sum(t), area, 1.0);
    assert_dirty_covers(t);
}

/* The convex fast path and the generic scanline rasterizer must agree on the same shape. */
static void test_raster_paths_agree(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    float convex[16], dense[32];
    for (int i = 0; i < 8; ++i) {
        float a = i * PI_F / 4 + 0.3f;
        convex[i * 2] = 31.7f + 25 * cosf(a);
        convex[i * 2 + 1] = 32.2f + 25 * sinf(a);
    }
    for (int i = 0; i < 8; ++i) {
        int j = (i + 1) % 8;
        dense[i * 4] = convex[i * 2];
        dense[i * 4 + 1] = convex[i * 2 + 1];
        dense[i * 4 + 2] = (convex[i * 2] + convex[j * 2]) / 2;
        dense[i * 4 + 3] = (convex[i * 2 + 1] + convex[j * 2 + 1]) / 2;
    }
    static uint8_t reference[W * H * 3];
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, convex, 8, &paint) == ESP_OK);
    memcpy(reference, t->pixels, sizeof(reference));
    double convex_area = coverage_sum(t);
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, dense, 16, &paint) == ESP_OK);
    assert_near(coverage_sum(t), convex_area, 1.0);
    /* The convex path approximates coverage by edge distance, least accurately at vertices; the scanline path is exact. */
    for (size_t i = 0; i < sizeof(reference); ++i) {
        TEST_ASSERT(abs(reference[i] - t->pixels[i]) <= 32);
    }
}

static void test_nonzero(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    float star[10];
    for (int i = 0; i < 5; ++i) {
        float a = -PI_F / 2 + i * 4 * PI_F / 5;
        star[i * 2] = 32 + 28 * cosf(a);
        star[i * 2 + 1] = 33 + 28 * sinf(a);
    }
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, star, 5, &paint) == ESP_OK);
    TEST_ASSERT(cov(t, 32, 33) == 255);
    TEST_ASSERT(cov(t, 1, 1) == 0 && cov(t, 62, 62) == 0);

    /* Overlapping squares: same winding fills the overlap once without double blending, opposite winding cancels. */
    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);
    paint.color.a = 128;
    for (int reverse = 0; reverse < 2; ++reverse) {
        canvas2d_path_reset(path);
        canvas2d_path_move_to(path, 10, 10);
        canvas2d_path_line_to(path, 40, 10);
        canvas2d_path_line_to(path, 40, 40);
        canvas2d_path_line_to(path, 10, 40);
        canvas2d_path_move_to(path, 20, 20);
        canvas2d_path_line_to(path, reverse ? 20 : 50, reverse ? 50 : 20);
        canvas2d_path_line_to(path, 50, 50);
        canvas2d_path_line_to(path, reverse ? 50 : 20, reverse ? 20 : 50);
        target_clear(t);
        TEST_ASSERT(canvas2d_fill_path(t->canvas, path, &paint) == ESP_OK);
        TEST_ASSERT(cov(t, 15, 15) == 128 && cov(t, 45, 45) == 128 && cov(t, 30, 30) == (reverse ? 0 : 128));
    }
    canvas2d_path_delete(path);
}

/* Operations reserve only the points they add, so a path can fill up to the limit exactly. */
static void test_path_limit(void)
{
    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);
    TEST_ASSERT(canvas2d_path_move_to(path, 0, 0) == ESP_OK);
    for (int i = 1; i < CANVAS2D_PATH_MAX_POINTS - 1; ++i) {
        TEST_ASSERT(canvas2d_path_line_to(path, (float)i, (float)(i & 1)) == ESP_OK);
    }
    float x = CANVAS2D_PATH_MAX_POINTS - 2, end = x + 100;
    TEST_ASSERT(canvas2d_path_quad_to(path, (x + end) / 2, 0, end, 0) == ESP_OK);
    TEST_ASSERT(canvas2d_path_line_to(path, 0, 5) == ESP_ERR_INVALID_SIZE);
    canvas2d_path_delete(path);
}

/* Overlapping stroke pieces and self-intersections must blend each pixel at most once. */
static void test_stroke_union(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color.a = 128;
    paint.width = 7.0f;
    const canvas2d_join_t joins[] = {CANVAS2D_JOIN_MITER, CANVAS2D_JOIN_ROUND, CANVAS2D_JOIN_BEVEL};
    const canvas2d_cap_t caps[] = {CANVAS2D_CAP_BUTT, CANVAS2D_CAP_ROUND, CANVAS2D_CAP_SQUARE};
    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);
    for (int k = 0; k < 3; ++k) {
        paint.join = joins[k];
        paint.cap = caps[k];
        canvas2d_path_reset(path);
        canvas2d_path_move_to(path, 6, 8);
        canvas2d_path_line_to(path, 56, 12);
        canvas2d_path_line_to(path, 10, 30);
        canvas2d_path_line_to(path, 50, 50);
        canvas2d_path_line_to(path, 30, 4);
        canvas2d_path_quad_to(path, 5, 60, 40, 58);
        target_clear(t);
        TEST_ASSERT(canvas2d_stroke_path(t->canvas, path, &paint) == ESP_OK);
        int peak = 0;
        for (int i = 0; i < W * H; ++i) {
            peak = t->pixels[i * 3 + 1] > peak ? t->pixels[i * 3 + 1] : peak;
        }
        TEST_ASSERT(peak == 128);
        assert_dirty_covers(t);
    }
    canvas2d_path_delete(path);
}

static void test_stroke_geometry(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.width = 4.0f;
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_line(t->canvas, 10, 20.5f, 50, 20.5f, &paint));
    assert_near(coverage_sum(t), 40 * 4, 0.5);
    paint.cap = CANVAS2D_CAP_ROUND;
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_line(t->canvas, 10, 20.5f, 50, 20.5f, &paint));
    assert_near(coverage_sum(t), 40 * 4 + PI_F * 4, 1.0);

    /* Closed-shape strokes are drawn inside the bounds. */
    paint = (canvas2d_paint_t)CANVAS2D_PAINT_DEFAULT();
    paint.width = 3.0f;
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_stroke_round_rect(t->canvas, 8, 8, 40, 30, 0, &paint));
    assert_near(coverage_sum(t), 40 * 30 - 34 * 24, 0.5);
    TEST_ASSERT(cov(t, 7, 20) == 0 && cov(t, 8, 20) == 255 && cov(t, 11, 20) == 0);
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_stroke_circle(t->canvas, 32, 32, 20, &paint));
    assert_near(coverage_sum(t), PI_F * (400 - 289), 2.0);

    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);
    TEST_ASSERT(canvas2d_path_arc(path, 32, 32, 20, 0, RAD(360), false) == ESP_OK);
    canvas2d_path_close(path);
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_path(t->canvas, path, &paint) == ESP_OK);
    /* Flattening is inscribed: the area deficit stays below perimeter * tolerance. */
    assert_near(coverage_sum(t), PI_F * 400, 2 * PI_F * 20 * CANVAS2D_PATH_TOLERANCE);

    /* Arc direction follows Canvas: a quarter turn counter-clockwise from 0 to 90 degrees sweeps the other 270. */
    const float major_segment = 200 * (3 * PI_F / 2 + 1);
    canvas2d_path_reset(path);
    TEST_ASSERT(canvas2d_path_arc(path, 32, 32, 20, 0, RAD(90), true) == ESP_OK);
    canvas2d_path_close(path);
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_path(t->canvas, path, &paint) == ESP_OK);
    assert_near(coverage_sum(t), major_segment, 2 * PI_F * 20 * CANVAS2D_PATH_TOLERANCE);
    TEST_ASSERT(cov(t, 32, 20) == 255 && cov(t, 44, 44) == 0);
    canvas2d_path_delete(path);
}

static void test_clip_and_state(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    target_clear(t);
    TEST_ASSERT(canvas2d_save(t->canvas) == ESP_OK);
    TEST_ASSERT(canvas2d_translate(t->canvas, 10, 10) == ESP_OK);
    TEST_ASSERT(canvas2d_clip(t->canvas, 0, 0, 20, 15) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(t->canvas, 10, 10, 30, &paint));
    float poly[] = {-50, -50, 90, -40, 70, 90, -40, 60, 0, 0, -45, 10, -48, 30, -30, 80, 20, 100};
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, poly, 9, &paint) == ESP_OK);
    TEST_ASSERT(canvas2d_restore(t->canvas) == ESP_OK);
    TEST_ASSERT(canvas2d_restore(t->canvas) == ESP_ERR_INVALID_STATE);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            bool inside = x >= 10 && x < 30 && y >= 10 && y < 25;
            TEST_ASSERT(cov(t, x, y) == (inside ? 255 : 0));
        }
    }
    TEST_ASSERT(t->dirty.x0 == 10 && t->dirty.y0 == 10 && t->dirty.x1 == 30 && t->dirty.y1 == 25);

    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 1e30f, 0, 10, 10, &paint));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, canvas2d_fill_circle(t->canvas, NAN, 0, 10, &paint));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, canvas2d_line(t->canvas, 0, 0, INFINITY, 0, &paint));
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, (float[]) {
        NAN, 0, 10, 0, 10, 10
    }, 3, &paint) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_fill_polygon(t->canvas, poly, SIZE_MAX / 2 + 1, &paint) == ESP_ERR_INVALID_SIZE);
    TEST_ASSERT(coverage_sum(t) == 0);

    /* Concave outlines with vertices on the canvas or clip edges must stay inside the row scratch buffers. */
    for (int clip = 0; clip < 2; ++clip) {
        target_clear(t);
        float left = clip ? 7.0f : 0.0f, right = clip ? 37.0f : (float)W;
        if (clip) {
            TEST_ASSERT(canvas2d_clip(t->canvas, left, 0, right - left, H) == ESP_OK);
        }
        for (int k = 1; k <= 80; ++k) {
            float s = (float)k / 7.0f, oy = (float)k / 13.0f;
            float shape[] = {0, 0, 2, 0, 2, 2, 1, 1, 0, 2};
            float at_left[10], at_right[10];
            for (int i = 0; i < 5; ++i) {
                at_left[i * 2] = left + shape[i * 2] * s;
                at_right[i * 2] = right - shape[i * 2] * s;
                at_left[i * 2 + 1] = at_right[i * 2 + 1] = oy + shape[i * 2 + 1] * s;
            }
            TEST_ASSERT(canvas2d_fill_polygon(t->canvas, at_left, 5, &paint) == ESP_OK);
            TEST_ASSERT(canvas2d_fill_polygon(t->canvas, at_right, 5, &paint) == ESP_OK);
        }
        assert_dirty_covers(t);
    }
}

static void test_aliased(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.antialias = false;
    paint.width = 3.0f;
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(t->canvas, 20.3f, 20.6f, 11.4f, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_line(t->canvas, 2.2f, 60.1f, 61.7f, 35.3f, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_arc(t->canvas, 40, 40, 15, RAD(30), RAD(250), &paint));
    for (int i = 0; i < W * H; ++i) {
        TEST_ASSERT(t->pixels[i * 3 + 1] == 0 || t->pixels[i * 3 + 1] == 255);
    }
    assert_near(coverage_sum(t) > 0, 1, 0);
}

static void test_gradient(target_t *t)
{
    canvas2d_gradient_t gradient;
    const canvas2d_stop_t stops[] = {
        {0.0f, {255, 0, 0, 255}},
        {1.0f, {0, 0, 255, 255}},
    };
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradient, 0, 0, W, 0, stops, 2) == ESP_OK);
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.gradient = &gradient;
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 0, 0, W, H, &paint));
    int previous_red = 256;
    for (int x = 0; x < W; ++x) {
        const uint8_t *p = &t->pixels[(5 * W + x) * 3];
        TEST_ASSERT(p[2] <= previous_red && abs(p[0] + p[2] - 255) <= 2);
        previous_red = p[2];
    }
    TEST_ASSERT(t->pixels[2] > 245 && t->pixels[(W - 1) * 3] > 245);

    const canvas2d_stop_t bad[] = {{0.6f, {0}}, {0.4f, {0}}};
    TEST_ASSERT(canvas2d_gradient_init_radial(&gradient, 0, 0, 10, bad, 2) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradient, 5, 5, 5, 5, stops, 2) == ESP_ERR_INVALID_ARG);
}

/* Long RGB565 runs use lookup tables; they must match the per-pixel exact blend of short runs. */
static void test_rgb565_runs(void)
{
    static target_t t;
    target_init(&t, CANVAS2D_FORMAT_RGB565);
    uint16_t *px = (uint16_t *)t.pixels;
    for (int x = 0; x < W; ++x) {
        px[x] = px[W + x] = (uint16_t)((uint32_t)x * 2654435761u >> 16);
    }
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = (canvas2d_color_t) {
        200, 100, 30, 77
    };
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t.canvas, 0, 0, W, 1, &paint));
    for (int x = 0; x < W; ++x) {
        TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t.canvas, (float)x, 1, 1, 1, &paint));
    }
    TEST_ASSERT(memcmp(px, px + W, W * sizeof(*px)) == 0);

    /* A faint gradient over black must keep its falloff: dithered 4x4 blocks average to the exact alpha. */
    canvas2d_gradient_t gradient;
    const canvas2d_stop_t stops[] = {{0.0f, {255, 255, 255, 64}}, {1.0f, {255, 255, 255, 0}}};
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradient, 0, 0, W, 0, stops, 2) == ESP_OK);
    paint = (canvas2d_paint_t) CANVAS2D_PAINT_DEFAULT();
    paint.gradient = &gradient;
    memset(t.pixels, 0, sizeof(t.pixels));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t.canvas, 0, 0, W, 4, &paint));
    for (int bx = 0; bx < W; bx += 4) {
        double sum = 0;
        for (int i = 0; i < 16; ++i) {
            uint32_t g6 = (px[(i / 4) * W + bx + i % 4] >> 5) & 63U;
            sum += (g6 << 2) | (g6 >> 4);
        }
        assert_near(sum / 16, 64.0 * (1.0 - (bx + 2.0) / W), 2.0);
    }
    canvas2d_delete(t.canvas);
}

static void test_text_and_image(target_t *t)
{
    canvas2d_text_options_t options = {.font_size = 24, .color = {255, 255, 255, 255}};
    int w = 0, h = 0;
    TEST_ASSERT(canvas2d_text_measure("Hi\nab", 5, &options, &w, &h) == ESP_OK);
    TEST_ASSERT(h == 48 && w > 0);
    int ascent = 0;
    TEST_ASSERT(canvas2d_text_metrics(&options, &ascent, &h) == ESP_OK && h == 24 && ascent > 12 && ascent < 24);
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "Hi", 2, &options) == ESP_OK);
    TEST_ASSERT(coverage_sum(t) > 0);
    assert_dirty_covers(t);
    options.font_size = 13;
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "W", 1, &options) == ESP_OK);
    bool partial = false;
    for (int i = 0; i < W * H; ++i) {
        partial = partial || (t->pixels[i * 3 + 1] > 0 && t->pixels[i * 3 + 1] < 255);
    }
    TEST_ASSERT(partial);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 0, 0, "\xff", 1, &options) == ESP_ERR_INVALID_ARG);

    const uint8_t rgb[] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    canvas2d_image_t image = {.pixels = rgb, .length = sizeof(rgb), .width = 2, .height = 2, .format = CANVAS2D_IMAGE_RGB888};
    canvas2d_image_options_t io = {.width = 4, .height = 4, .opacity = 255};
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image(t->canvas, 10, 10, &image, &io) == ESP_OK);
    const uint8_t *p = &t->pixels[(11 * W + 11) * 3], *q = &t->pixels[(13 * W + 13) * 3];
    TEST_ASSERT(p[2] == 255 && p[1] == 0 && q[0] == 255 && q[1] == 255);
    TEST_ASSERT(t->dirty.x0 == 10 && t->dirty.x1 == 14 && t->dirty.y0 == 10 && t->dirty.y1 == 14);
}

/* Drawing into a transparent layer and compositing it must match drawing directly (source-over associativity). */
static void test_layers(void)
{
    static _Alignas(4) uint8_t layer[W * H * 4];
    static uint8_t direct[W * H * 3], composed[W * H * 3];
    canvas2d_handle_t argb, bgr;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = layer, .width = W, .height = H, .stride = W * 4, .format = CANVAS2D_FORMAT_ARGB8888,
    }, &argb) == ESP_OK);
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = direct, .width = W, .height = H, .stride = W * 3, .format = CANVAS2D_FORMAT_BGR888,
    }, &bgr) == ESP_OK);
    canvas2d_clear(argb, (canvas2d_color_t) {
        9, 9, 9, 0
    });
    for (size_t i = 0; i < sizeof(layer); ++i) {
        TEST_ASSERT(layer[i] == 0);
    }
    for (int i = 0; i < W * H * 3; ++i) {
        direct[i] = composed[i] = (uint8_t)(i * 37);
    }
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = (canvas2d_color_t) {
        240, 120, 30, 160
    };
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(argb, 30, 30, 20, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(bgr, 30, 30, 20, &paint));
    canvas2d_image_t image = {.pixels = layer, .length = sizeof(layer), .width = W, .height = H,
                              .format = CANVAS2D_IMAGE_ARGB8888
                             };
    TEST_ASSERT(canvas2d_begin(bgr, composed) == ESP_OK);
    TEST_ASSERT(canvas2d_draw_image(bgr, 0, 0, &image, NULL) == ESP_OK);
    for (int i = 0; i < W * H * 3; ++i) {
        TEST_ASSERT(abs(direct[i] - composed[i]) <= 2);
    }
    canvas2d_delete(bgr);

    /* RGB565 targets composite with a packed-lane blend, both unscaled and through the transformed path;
     * each channel must stay within one step of the exact source-over. */
    static uint16_t base565[W * H], composed565[W * H], transformed565[W * H];
    canvas2d_handle_t rgb565;
    for (int i = 0; i < W * H; ++i) {
        base565[i] = composed565[i] = transformed565[i] = (uint16_t)((uint32_t)i * 2654435761u >> 16);
    }
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)composed565, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
    }, &rgb565) == ESP_OK);
    TEST_ASSERT(canvas2d_draw_image(rgb565, 0, 0, &image, NULL) == ESP_OK);
    TEST_ASSERT(canvas2d_begin(rgb565, (uint8_t *)transformed565) == ESP_OK);
    canvas2d_transform_options_t o = {.transform = {1, 0, 0, 1, 0, 0}, .opacity = 255};
    TEST_ASSERT(canvas2d_draw_image_transformed(rgb565, &image, &o) == ESP_OK);
    const int shifts[] = {11, 5, 0}, bits[] = {5, 6, 5}, source_bytes[] = {2, 1, 0};
    for (int i = 0; i < W * H; ++i) {
        TEST_ASSERT(composed565[i] == transformed565[i]);
        int a = layer[i * 4 + 3];
        for (int c = 0; c < 3; ++c) {
            int mask = (1 << bits[c]) - 1, d = base565[i] >> shifts[c] & mask;
            double d8 = (double)((d << (8 - bits[c])) | (d >> (2 * bits[c] - 8)));
            double expected = (layer[i * 4 + source_bytes[c]] + d8 * (255 - a) / 255.0) * mask / 255.0;
            TEST_ASSERT(fabs((composed565[i] >> shifts[c] & mask) - expected) <= 1.0);
        }
    }
    canvas2d_delete(rgb565);
    canvas2d_delete(argb);
}

/* RGB565 nearest-scaled rows: opaque copies sample exactly, faded composites stay within one step of source-over. */
static void test_scaled_rgb565(void)
{
    /* A negative x clips the first columns, so stepping starts mid-pixel. */
    enum { SW = 5, SH = 3, DX = -2, DY = 4, DW = 13, DH = 7, OPACITY = 160 };
    static uint16_t base[W * H], out[W * H], src565[SW * SH];
    static _Alignas(4) uint8_t argb[SW * SH * 4];
    for (int i = 0; i < SW * SH; ++i) {
        src565[i] = (uint16_t)((uint32_t)(i + 7) * 2654435761u >> 16);
        uint8_t a = (uint8_t)(i * 37 % 256);
        argb[i * 4 + 0] = (uint8_t)(a * (i % 3) / 2);
        argb[i * 4 + 1] = (uint8_t)(a / 2);
        argb[i * 4 + 2] = a;
        argb[i * 4 + 3] = a;
    }
    for (int i = 0; i < W * H; ++i) {
        base[i] = (uint16_t)((uint32_t)i * 2654435761u >> 16);
    }
    canvas2d_handle_t canvas;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)out, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
    }, &canvas) == ESP_OK);
    const canvas2d_image_t images[] = {
        {.pixels = (const uint8_t *)src565, .length = sizeof(src565), .width = SW, .height = SH, .format = CANVAS2D_IMAGE_RGB565},
        {.pixels = argb, .length = sizeof(argb), .width = SW, .height = SH, .format = CANVAS2D_IMAGE_ARGB8888},
    };
    const int shifts[] = {11, 5, 0}, bits[] = {5, 6, 5}, argb_bytes[] = {2, 1, 0};
    for (int n = 0; n < 2; ++n) {
        for (int opacity = OPACITY; opacity <= 255; opacity += 255 - OPACITY) {
            memcpy(out, base, sizeof(out));
            canvas2d_image_options_t io = {.width = DW, .height = DH, .opacity = (uint8_t)opacity};
            TEST_ASSERT(canvas2d_draw_image(canvas, DX, DY, &images[n], &io) == ESP_OK);
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    int i = y * W + x;
                    if (x < DX || x >= DX + DW || y < DY || y >= DY + DH) {
                        TEST_ASSERT(out[i] == base[i]);
                        continue;
                    }
                    int s = (y - DY) * SH / DH * SW + (x - DX) * SW / DW;
                    if (n == 0 && opacity == 255) {
                        TEST_ASSERT(out[i] == src565[s]);
                        continue;
                    }
                    double f = opacity / 255.0, a = n ? argb[s * 4 + 3] * f : opacity;
                    for (int c = 0; c < 3; ++c) {
                        int mask = (1 << bits[c]) - 1, d = base[i] >> shifts[c] & mask;
                        double d8 = (double)((d << (8 - bits[c])) | (d >> (2 * bits[c] - 8))), s8;
                        if (n) {
                            s8 = argb[s * 4 + argb_bytes[c]];
                        } else {
                            int v = src565[s] >> shifts[c] & mask;
                            s8 = (double)((v << (8 - bits[c])) | (v >> (2 * bits[c] - 8)));
                        }
                        double expected = (s8 * f + d8 * (255 - a) / 255.0) * mask / 255.0;
                        TEST_ASSERT(fabs((out[i] >> shifts[c] & mask) - expected) <= 1.0);
                    }
                }
            }
        }
    }
    /* Smooth RGB565->RGB565 fast path: upscale, downscale, mirrored (du < 0), 1xN border and non-zero backdrop. */
    static uint8_t ref_bgr[W * H * 3];
    canvas2d_handle_t exact;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = ref_bgr, .width = W, .height = H, .stride = W * 3, .format = CANVAS2D_FORMAT_BGR888,
    }, &exact) == ESP_OK);
    const canvas2d_image_t strip_img = {
        .pixels = (const uint8_t *)src565, .length = 4 * sizeof(uint16_t),
        .width = 4, .height = 1, .format = CANVAS2D_IMAGE_RGB565,
    };
    const struct {
        const canvas2d_image_t *img;
        float dw, dh;
        bool mirror_x;
    } smooth_cases[] = {
        {&images[0], 23, 17, false},
        {&images[0], 4, 3, false},
        {&images[0], 19, 13, true},
        {&strip_img, 12, 5, false},
    };
    for (size_t sc = 0; sc < sizeof(smooth_cases) / sizeof(smooth_cases[0]); ++sc) {
        for (int i = 0; i < W * H; ++i) {
            out[i] = 0x39E7;
            ref_bgr[i * 3] = 56;
            ref_bgr[i * 3 + 1] = 60;
            ref_bgr[i * 3 + 2] = 56;
        }
        const canvas2d_affine_t ident = {1, 0, 0, 1, 0, 0};
        canvas2d_set_transform(canvas, &ident);
        canvas2d_set_transform(exact, &ident);
        if (smooth_cases[sc].mirror_x) {
            canvas2d_translate(canvas, 34, 6);
            canvas2d_scale(canvas, -1.0f, 1.0f);
            canvas2d_translate(exact, 34, 6);
            canvas2d_scale(exact, -1.0f, 1.0f);
        }
        canvas2d_image_options_t smooth_io = {
            .width = smooth_cases[sc].dw, .height = smooth_cases[sc].dh, .opacity = 255, .smooth = true,
        };
        float x = smooth_cases[sc].mirror_x ? 0 : 5, y = smooth_cases[sc].mirror_x ? 0 : 6;
        TEST_ASSERT(canvas2d_draw_image(canvas, x, y, smooth_cases[sc].img, &smooth_io) == ESP_OK);
        TEST_ASSERT(canvas2d_draw_image(exact, x, y, smooth_cases[sc].img, &smooth_io) == ESP_OK);
        for (int i = 0; i < W * H; ++i) {
            for (int c = 0; c < 3; ++c) {
                int mask = (1 << bits[c]) - 1;
                int got = (out[i] >> shifts[c]) & mask;
                double exp = (double)ref_bgr[i * 3 + argb_bytes[c]] * mask / 255.0;
                /* 5-bit bilinear weights (step 1/32) bound error to mask/32 + rounding (<= 0.75 LSB). */
                double tol = (double)mask / 32.0 + 0.75;
                TEST_ASSERT(fabs(got - exp) <= tol);
            }
        }
    }
    canvas2d_delete(exact);
    canvas2d_delete(canvas);
}

/* RGB565 gradients step offsets incrementally; they must track the per-pixel gradient of 24-bit targets. */
static void test_gradient_rgb565(void)
{
    static uint16_t out[W * H];
    static uint8_t reference[W * H * 3];
    canvas2d_handle_t fast, exact;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)out, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
    }, &fast) == ESP_OK);
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = reference, .width = W, .height = H, .stride = W * 3, .format = CANVAS2D_FORMAT_BGR888,
    }, &exact) == ESP_OK);
    const canvas2d_stop_t stops[] = {{0.0f, {250, 20, 0, 255}}, {0.5f, {20, 240, 60, 255}}, {1.0f, {0, 30, 255, 255}}};
    canvas2d_gradient_t gradients[4];
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradients[0], 0, 3, 0, H - 5, stops, 3) == ESP_OK);
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradients[1], 2, 0, W - 3, H - 9, stops, 3) == ESP_OK);
    TEST_ASSERT(canvas2d_gradient_init_radial(&gradients[2], 21.3f, 37.6f, 29.0f, stops, 3) == ESP_OK);
    TEST_ASSERT(canvas2d_gradient_init_radial(&gradients[3], 20.5f, 0.5f, 1e-20f, stops, 3) == ESP_OK);
    const int shifts[] = {11, 5, 0}, bits[] = {5, 6, 5}, bgr_bytes[] = {2, 1, 0};
    for (int n = 0; n < 4; ++n) {
        canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
        paint.gradient = &gradients[n];
        /* An odd start and width exercise the unaligned first pixel and the odd tail of paired stores. */
        TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(fast, 3, 0, W - 6, H, &paint));
        TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(exact, 3, 0, W - 6, H, &paint));
        for (int i = 0; i < W * H; ++i) {
            for (int c = 0; c < 3; ++c) {
                int mask = (1 << bits[c]) - 1, v = out[i] >> shifts[c] & mask;
                /* Dithering adds under one step before the low bits are truncated. */
                TEST_ASSERT(fabs(v - reference[i * 3 + bgr_bytes[c]] * (mask + 1) / 256.0) <= 1.0);
            }
        }
    }
    canvas2d_delete(fast);
    canvas2d_delete(exact);
}

typedef struct {
    int calls;
    esp_err_t result;
    canvas2d_accel_copy_t last;
} accel_probe_t;

/* A software stand-in for a hardware scaler, filtering differently (pixel replication) from the CPU path. */
static esp_err_t accel_probe_copy(void *ctx, const canvas2d_accel_copy_t *copy)
{
    accel_probe_t *probe = ctx;
    probe->calls++;
    probe->last = *copy;
    if (probe->result != ESP_OK) {
        return probe->result;
    }
    const uint16_t *src = (const uint16_t *)copy->src;
    uint16_t *dst = (uint16_t *)copy->dst;
    for (int y = 0; y < copy->height * copy->scale; ++y) {
        for (int x = 0; x < copy->width * copy->scale; ++x) {
            dst[(copy->dst_y + y) * copy->dst_width + copy->dst_x + x] =
                src[(copy->src_y + y / copy->scale) * copy->src_width + copy->src_x + x / copy->scale];
        }
    }
    return ESP_OK;
}

/* Only smooth, integer-scaled, pixel-aligned opaque copies go to the accelerator; everything else, and every
 * declined copy, renders exactly as without one. */
static void test_accel_copy(void)
{
    static uint16_t source[8 * 6], cpu[W * H], accel[W * H];
    for (int i = 0; i < 8 * 6; ++i) {
        source[i] = (uint16_t)(i * 1103u + 7u);
    }
    const canvas2d_image_t image = {.pixels = (const uint8_t *)source, .length = sizeof(source), .width = 8, .height = 6,
                                    .format = CANVAS2D_IMAGE_RGB565
                                   };
    accel_probe_t probe = {.result = ESP_OK};
    canvas2d_handle_t plain, fast;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)cpu, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
    }, &plain) == ESP_OK);
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)accel, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
        .accel_copy = accel_probe_copy, .accel_ctx = &probe,
    }, &fast) == ESP_OK);
    const struct {
        canvas2d_affine_t transform;
        esp_err_t result;
        bool smooth, clip, offered;
    } cases[] = {
        {{2, 0, 0, 2, 4, 6}, ESP_OK, true, false, true},
        {{3, 0, 0, 3, 10, 2}, ESP_ERR_NOT_SUPPORTED, true, false, true},
        {{2, 0, 0, 2, 4, 6}, ESP_OK, false, false, false},
        {{2, 0, 0, 2, 4.5f, 6}, ESP_OK, true, false, false},
        {{2, 0, 0, 1, 4, 6}, ESP_OK, true, false, false},
        {{2, 0, 0, 2, 4, 6}, ESP_OK, true, true, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memset(cpu, 0x5a, sizeof(cpu));
        memset(accel, 0x5a, sizeof(accel));
        probe = (accel_probe_t) {
            .result = cases[i].result
        };
        TEST_ASSERT(canvas2d_save(plain) == ESP_OK && canvas2d_save(fast) == ESP_OK);
        if (cases[i].clip) {
            TEST_ASSERT(canvas2d_clip(plain, 0, 0, 12, H) == ESP_OK && canvas2d_clip(fast, 0, 0, 12, H) == ESP_OK);
        }
        canvas2d_transform_options_t o = {.transform = cases[i].transform, .opacity = 255, .smooth = cases[i].smooth};
        TEST_ASSERT(canvas2d_draw_image_transformed(plain, &image, &o) == ESP_OK);
        TEST_ASSERT(canvas2d_draw_image_transformed(fast, &image, &o) == ESP_OK);
        TEST_ASSERT(probe.calls == (cases[i].offered ? 1 : 0));
        if (!cases[i].offered || cases[i].result != ESP_OK) {
            TEST_ASSERT(memcmp(cpu, accel, sizeof(cpu)) == 0);
        }
        if (cases[i].offered) {
            TEST_ASSERT(probe.last.dst_x == (int)cases[i].transform.e && probe.last.dst_y == (int)cases[i].transform.f);
            TEST_ASSERT(probe.last.width == 8 && probe.last.height == 6 && probe.last.scale == (int)cases[i].transform.a);
        }
        TEST_ASSERT(canvas2d_restore(plain) == ESP_OK && canvas2d_restore(fast) == ESP_OK);
    }
    canvas2d_delete(plain);
    canvas2d_delete(fast);
}

/* Every source format takes its own sampling path; all must place the same texels. */
static void test_transformed_image_format(target_t *t, canvas2d_image_format_t format, int bpp)
{
    uint8_t pixels[6 * 4 * 4];
    for (size_t i = 0; i < sizeof(pixels); ++i) {
        pixels[i] = bpp == 4 && i % 4 == 3 ? 255 : (uint8_t)(i * 11 + 7);
    }
    canvas2d_image_t image = {.pixels = pixels, .length = (size_t)6 * 4 * bpp, .width = 6, .height = 4, .format = format};
    static uint8_t reference[W * H * 3];
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image(t->canvas, 5, 7, &image, NULL) == ESP_OK);
    memcpy(reference, t->pixels, sizeof(reference));
    canvas2d_transform_options_t o = {.transform = {1, 0, 0, 1, 5, 7}, .opacity = 255};
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
    TEST_ASSERT(memcmp(reference, t->pixels, sizeof(reference)) == 0);

    /* A quarter turn about the origin sends source pixel (i, j) to device pixel (20 - 1 - j, 10 + i). */
    o.transform = (canvas2d_affine_t) {
        0, 1, -1, 0, 20, 10
    };
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 6; ++i) {
            TEST_ASSERT(memcmp(&t->pixels[((10 + i) * W + 19 - j) * 3], &reference[((7 + j) * W + 5 + i) * 3], 3) == 0);
        }
    }
    assert_dirty_covers(t);

    /* Nearest 2x upscale replicates each texel into a 2x2 block. */
    o.transform = (canvas2d_affine_t) {
        2, 0, 0, 2, 5, 7
    };
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 12; ++x) {
            TEST_ASSERT(memcmp(&t->pixels[((7 + y) * W + 5 + x) * 3], &reference[((7 + y / 2) * W + 5 + x / 2) * 3], 3) == 0);
        }
    }

    /* At fractional offsets, nearest sampling writes exactly the pixels whose centers land inside the source. */
    const float offsets[][2] = {{0.75f, 0.25f}, {3.4f, 5.6f}};
    for (size_t n = 0; n < sizeof(offsets) / sizeof(offsets[0]); ++n) {
        float ox = offsets[n][0], oy = offsets[n][1];
        for (int i = 0; i < W * H * 3; ++i) {
            t->pixels[i] = (uint8_t)(i / (W * 3) * 7 + 1);
        }
        o = (canvas2d_transform_options_t) {
            .transform = {2, 0, 0, 2, ox, oy}, .opacity = 255
        };
        TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
        for (int y = 0; y < 20; ++y) {
            for (int x = 0; x < 20; ++x) {
                float u = ((float)x + 0.5f - ox) / 2, v = ((float)y + 0.5f - oy) / 2;
                const uint8_t *px = &t->pixels[(y * W + x) * 3];
                if (u >= 0 && u < 6 && v >= 0 && v < 4) {
                    TEST_ASSERT(memcmp(px, &reference[((7 + (int)v) * W + 5 + (int)u) * 3], 3) == 0);
                } else {
                    uint8_t bg = (uint8_t)(y * 7 + 1);
                    TEST_ASSERT(px[0] == bg && px[1] == bg && px[2] == bg);
                }
            }
        }
    }

    /* Smooth scaling keeps the covered area: a white 6x4 source scaled by 3.5 covers 21x14 pixels. */
    memset(pixels, 255, sizeof(pixels));
    o = (canvas2d_transform_options_t) {
        .transform = {3.5f, 0, 0, 3.5f, 10.3f, 12.6f}, .opacity = 255, .smooth = true
    };
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
    assert_near(coverage_sum(t), 21 * 14, 21 + 14);
    TEST_ASSERT(cov(t, 20, 19) == 255);
    assert_dirty_covers(t);
    o.transform = (canvas2d_affine_t) {
        1, 2, 0.5f, 1, 0, 0
    };
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
    /* Extreme minification steps beyond the fixed-point range and samples in floating point. */
    o.transform = (canvas2d_affine_t) {
        0.0005f, 0, 0, 2, 40, 3
    };
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_OK);
    TEST_ASSERT(coverage_sum(t) <= 2 * 4 * 2);
    o.transform.a = NAN;
    TEST_ASSERT(canvas2d_draw_image_transformed(t->canvas, &image, &o) == ESP_ERR_INVALID_ARG);
}

static void test_transformed_image(target_t *t)
{
    test_transformed_image_format(t, CANVAS2D_IMAGE_RGB888, 3);
    test_transformed_image_format(t, CANVAS2D_IMAGE_BGR888, 3);
    test_transformed_image_format(t, CANVAS2D_IMAGE_ARGB8888, 4);
}

static void test_shadow(target_t *t)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    for (int radius = 0; radius <= 8; radius += 8) {
        target_clear(t);
        TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_shadow(t->canvas, 16, 18, 32, 24, (float)radius, 10, &paint));
        double area = 32.0 * 24.0 - (4 - PI_F) * radius * radius;
        assert_near(coverage_sum(t), area, area * 0.03);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W / 2; ++x) {
                TEST_ASSERT(abs(cov(t, x, y) - cov(t, W - 1 - x, y)) <= 2);
            }
        }
        TEST_ASSERT(cov(t, 32, 30) > 200 && cov(t, 16, 30) > 90 && cov(t, 16, 30) < 165);
        assert_dirty_covers(t);
    }
    static uint8_t sharp[W * H * 3];
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_round_rect(t->canvas, 10, 10, 30, 20, 6, &paint));
    memcpy(sharp, t->pixels, sizeof(sharp));
    target_clear(t);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_shadow(t->canvas, 10, 10, 30, 20, 6, 0.2f, &paint));
    TEST_ASSERT(memcmp(sharp, t->pixels, sizeof(sharp)) == 0);

    /* Shadows borrow the rasterizer's row cells; a later path fill must not see their contents. */
    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);
    TEST_ASSERT(canvas2d_path_move_to(path, 8, 6.5f) == ESP_OK);
    TEST_ASSERT(canvas2d_path_line_to(path, 30, 6.5f) == ESP_OK);
    TEST_ASSERT(canvas2d_path_quad_to(path, 27, 30, 19, 30) == ESP_OK);
    TEST_ASSERT(canvas2d_path_quad_to(path, 11, 30, 8, 6.5f) == ESP_OK);
    canvas2d_path_close(path);
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_path(t->canvas, path, &paint) == ESP_OK);
    memcpy(sharp, t->pixels, sizeof(sharp));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_shadow(t->canvas, 4, 36, 50, 20, 8, 10, &paint));
    target_clear(t);
    TEST_ASSERT(canvas2d_fill_path(t->canvas, path, &paint) == ESP_OK);
    TEST_ASSERT(memcmp(sharp, t->pixels, sizeof(sharp)) == 0);
    canvas2d_path_delete(path);
}

static canvas2d_mesh_options_t mesh_options(void)
{
    canvas2d_mesh_options_t o = {.color = {255, 255, 255, 255}};
    canvas2d_mat4_identity(&o.model);
    canvas2d_mat4_identity(&o.view_projection);
    return o;
}

static int count_lit(const target_t *t)
{
    int n = 0;
    for (int i = 0; i < W * H; ++i) {
        n += t->pixels[i * 3] || t->pixels[i * 3 + 1] || t->pixels[i * 3 + 2];
    }
    return n;
}

static void test_mesh(target_t *t)
{
    /* Two triangles sharing a slanted edge tile their quad: every pixel center belongs to exactly one. */
    const float quad[] = {-0.83f, -0.71f, 0, 0.77f, -0.93f, 0, 0.91f, 0.69f, 0, -0.62f, 0.88f, 0};
    const uint16_t first[] = {0, 1, 2}, second[] = {0, 2, 3}, both[] = {0, 1, 2, 0, 2, 3};
    canvas2d_mesh_options_t o = mesh_options();
    canvas2d_mesh_t mesh = {.positions = quad, .vertex_count = 4, .indices = first, .index_count = 3};
    static uint8_t a[W * H * 3];
    size_t drawn = 0;
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, &drawn) == ESP_OK && drawn == 1);
    memcpy(a, t->pixels, sizeof(a));
    int count_a = count_lit(t);
    mesh.indices = second;
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, NULL) == ESP_OK);
    int count_b = count_lit(t);
    for (int i = 0; i < W * H; ++i) {
        TEST_ASSERT(!(a[i * 3] && t->pixels[i * 3]));
    }
    mesh.indices = both;
    mesh.index_count = 6;
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, &drawn) == ESP_OK && drawn == 2);
    TEST_ASSERT(count_lit(t) == count_a + count_b);
    /* The quad spans 2.5477 of the 4 square clip units. */
    assert_near(count_lit(t), 2.5477 / 4 * W * H, 40);
    assert_dirty_covers(t);

    /* Reversed winding faces away and is culled. */
    const uint16_t reversed[] = {0, 2, 1};
    mesh.indices = reversed;
    mesh.index_count = 3;
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, &drawn) == ESP_OK && drawn == 0 && count_lit(t) == 0);
    o.cull = CANVAS2D_CULL_NONE;
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, &drawn) == ESP_OK && drawn == 1);

    /* The nearer triangle wins regardless of drawing order. */
    static uint16_t zbuf[W * H];
    canvas2d_depth_t depth = {.values = zbuf, .width = W, .height = H};
    const float layers[] = {-1, -1, 0.5f, 1, -1, 0.5f, 0, 1, 0.5f, -1, -1, -0.5f, 1, -1, -0.5f, 0, 1, -0.5f};
    const canvas2d_color_t colors[] = {{255, 0, 0, 255}, {255, 0, 0, 255}, {255, 0, 0, 255},
        {0, 0, 255, 255}, {0, 0, 255, 255}, {0, 0, 255, 255}
    };
    mesh = (canvas2d_mesh_t) {
        .positions = layers, .colors = colors, .vertex_count = 6
    };
    o = mesh_options();
    o.depth = &depth;
    memset(zbuf, 0xFF, sizeof(zbuf));
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, &drawn) == ESP_OK && drawn == 2);
    const uint8_t *center = &t->pixels[(32 * W + 32) * 3];
    TEST_ASSERT(center[0] == 255 && center[2] == 0);

    /* A camera looking at a point projects it to the viewport center; geometry behind the eye is clipped. */
    canvas2d_mat4_t projection, view;
    const float eye[3] = {3, 2, 5}, target[3] = {0.5f, 0, -1}, up[3] = {0, 1, 0};
    TEST_ASSERT(canvas2d_mat4_perspective(&projection, RAD(60), 1, 0.5f, 50) == ESP_OK);
    TEST_ASSERT(canvas2d_mat4_look_at(&view, eye, target, up) == ESP_OK);
    canvas2d_mat4_multiply(&o.view_projection, &projection, &view);
    const float *m = o.view_projection.m;
    float cx = m[0] * 0.5f + m[8] * -1 + m[12], cy = m[1] * 0.5f + m[9] * -1 + m[13], cw = m[3] * 0.5f + m[11] * -1 + m[15];
    assert_near(cx / cw, 0, 1e-4);
    assert_near(cy / cw, 0, 1e-4);
    const float crossing[] = {0.5f, -0.2f, -1, 0.3f, 0.2f, -1, 6, 0, 8};
    mesh = (canvas2d_mesh_t) {
        .positions = crossing, .vertex_count = 3
    };
    o.depth = NULL;
    o.cull = CANVAS2D_CULL_NONE;
    target_clear(t);
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, &drawn) == ESP_OK && drawn >= 1 && count_lit(t) > 0);
    assert_dirty_covers(t);
    const float bad[] = {0, 0, NAN, 1, 0, 0, 0, 1, 0};
    mesh.positions = bad;
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, NULL) == ESP_ERR_INVALID_ARG);

    /* RGB565 fast paths: flat shading, textured 16-px perspective subdivision, prevalidated lighting and AABB culling. */
    static uint16_t fb565[W * H], fb565_ref[W * H], z565[W * H], tex_pow2[16], tex_np2[15];
    for (int i = 0; i < 16; ++i) {
        tex_pow2[i] = (uint16_t)(((i * 2) << 11) | ((i * 4) << 5) | (31 - i * 2));
    }
    for (int i = 0; i < 15; ++i) {
        tex_np2[i] = (uint16_t)((((i * 2 + 1) & 31) << 11) | ((i * 4) << 5) | (i * 2));
    }
    canvas2d_handle_t c565, c565_ref;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)fb565, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
    }, &c565) == ESP_OK);
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = (uint8_t *)fb565_ref, .width = W, .height = H, .stride = W * 2, .format = CANVAS2D_FORMAT_RGB565,
    }, &c565_ref) == ESP_OK);

    const float qpos[] = {-0.8f, -0.8f, 0, 0.8f, -0.8f, 0, 0.8f, 0.8f, 0, -0.8f, 0.8f, 0};
    const float qnrm[] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float quv[] = {0, 0, 2.5f, 0, 2.5f, 2.5f, 0, 2.5f};
    const float qbounds[6] = {-0.8f, -0.8f, 0, 0.8f, 0.8f, 0};
    canvas2d_mesh_t qmesh = {
        .positions = qpos, .normals = qnrm, .uvs = quv, .vertex_count = 4,
        .indices = both, .index_count = 6, .bounds = qbounds, .prevalidated = true,
    };
    canvas2d_mesh_t qmesh_raw = qmesh;
    qmesh_raw.prevalidated = false;
    qmesh_raw.bounds = NULL;

    /* Prevalidated lighting must match non-prevalidated lighting pixel-for-pixel. */
    o = mesh_options();
    o.lighting = true;
    o.light_direction[0] = 0.3f;
    o.light_direction[1] = 0.6f;
    o.light_direction[2] = 0.7f;
    o.ambient = (canvas2d_color_t) {
        40, 40, 40, 255
    };
    o.light_color = (canvas2d_color_t) {
        215, 215, 215, 255
    };
    o.color = (canvas2d_color_t) {
        220, 140, 60, 255
    };
    canvas2d_mat4_rotate(&o.model, 0.4f, 0, 1, 0);
    memset(fb565, 0, sizeof(fb565));
    memset(fb565_ref, 0, sizeof(fb565_ref));
    TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh, &o, &drawn) == ESP_OK && drawn == 2);
    TEST_ASSERT(canvas2d_draw_mesh(c565_ref, &qmesh_raw, &o, &drawn) == ESP_OK && drawn == 2);
    TEST_ASSERT_EQUAL_MEMORY(fb565_ref, fb565, sizeof(fb565));

    /* Non-uniform scale must fall back to per-vertex normal transform and match reference. */
    canvas2d_mat4_scale(&o.model, 2.0f, 0.5f, 1.0f);
    memset(fb565, 0, sizeof(fb565));
    memset(fb565_ref, 0, sizeof(fb565_ref));
    TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh, &o, &drawn) == ESP_OK && drawn == 2);
    TEST_ASSERT(canvas2d_draw_mesh(c565_ref, &qmesh_raw, &o, &drawn) == ESP_OK && drawn == 2);
    TEST_ASSERT_EQUAL_MEMORY(fb565_ref, fb565, sizeof(fb565));

    /* Prevalidated mesh with indices but zero vertices must still be rejected. */
    canvas2d_mesh_t empty_prevalid = qmesh;
    empty_prevalid.vertex_count = 0;
    TEST_ASSERT(canvas2d_draw_mesh(c565, &empty_prevalid, &o, &drawn) == ESP_ERR_INVALID_ARG);

    /* Off-screen and behind-camera AABBs are rejected even without prevalidated; non-finite bounds fail validation. */
    canvas2d_mat4_identity(&o.model);
    canvas2d_mat4_translate(&o.model, 5.0f, 0.0f, 0.0f);
    canvas2d_mesh_t qmesh_bounds_only = qmesh_raw;
    qmesh_bounds_only.bounds = qbounds;
    TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh_bounds_only, &o, &drawn) == ESP_OK && drawn == 0);
    const float bad_bounds[6] = {0, 0, NAN, 1, 1, 1};
    qmesh_bounds_only.bounds = bad_bounds;
    TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh_bounds_only, &o, &drawn) == ESP_ERR_INVALID_ARG);
    canvas2d_mat4_t persp, pview;
    const float peye[3] = {0, 0, 3}, ptgt[3] = {0, 0, 0}, pup[3] = {0, 1, 0};
    TEST_ASSERT(canvas2d_mat4_perspective(&persp, 1.0f, 1.0f, 0.5f, 20.0f) == ESP_OK);
    TEST_ASSERT(canvas2d_mat4_look_at(&pview, peye, ptgt, pup) == ESP_OK);
    canvas2d_mat4_multiply(&o.view_projection, &persp, &pview);
    canvas2d_mat4_identity(&o.model);
    canvas2d_mat4_translate(&o.model, 0.0f, 0.0f, 5.0f); /* behind camera (negative clip w) */
    TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh, &o, &drawn) == ESP_OK && drawn == 0);

    /* Textured RGB565 fast path under perspective projection vs BGR888 reference (generic unfogged + fogged). */
    static uint8_t fb_bgr[W * H * 3];
    static uint16_t z_bgr[W * H];
    canvas2d_handle_t c_bgr;
    TEST_ASSERT(canvas2d_create(&(canvas2d_config_t) {
        .pixels = fb_bgr, .width = W, .height = H, .stride = W * 3, .format = CANVAS2D_FORMAT_BGR888,
    }, &c_bgr) == ESP_OK);
    const canvas2d_image_t tex_imgs[2] = {
        {.pixels = (const uint8_t *)tex_pow2, .length = sizeof(tex_pow2), .width = 4, .height = 4, .format = CANVAS2D_IMAGE_RGB565},
        {.pixels = (const uint8_t *)tex_np2, .length = sizeof(tex_np2), .width = 5, .height = 3, .format = CANVAS2D_IMAGE_RGB565},
    };
    const float quv_neg[] = {-1.5f, -1.5f, 2.0f, -1.5f, 2.0f, 2.0f, -1.5f, 2.0f};
    qmesh.uvs = quv_neg;
    canvas2d_depth_t d565 = {.values = z565, .width = W, .height = H};
    canvas2d_depth_t dbgr = {.values = z_bgr, .width = W, .height = H};
    const canvas2d_color_t tex_colors[2] = {{255, 255, 255, 255}, {200, 180, 160, 255}};
    for (int k = 0; k < 2; ++k) {
        o = mesh_options();
        canvas2d_mat4_multiply(&o.view_projection, &persp, &pview);
        canvas2d_mat4_rotate(&o.model, 0.35f, 0, 1, 0);
        o.texture = &tex_imgs[k];
        o.fog = (k == 1);
        o.fog_near = 1.5f;
        o.fog_far = 5.0f;
        o.fog_color = (canvas2d_color_t) {
            120, 140, 160, 255
        };
        o.color = tex_colors[k];
        memset(z565, 0xFF, sizeof(z565));
        memset(z_bgr, 0xFF, sizeof(z_bgr));
        memset(fb565, 0, sizeof(fb565));
        memset(fb_bgr, 0, sizeof(fb_bgr));
        o.depth = &d565;
        TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh, &o, &drawn) == ESP_OK && drawn == 2);
        o.depth = &dbgr;
        TEST_ASSERT(canvas2d_draw_mesh(c_bgr, &qmesh, &o, &drawn) == ESP_OK && drawn == 2);
        TEST_ASSERT(fb565[32 * W + 32] != 0 && z565[32 * W + 32] < 0xFFFF);
        for (int i = 0; i < W * H; ++i) {
            TEST_ASSERT_EQUAL(z_bgr[i] < 0xFFFF, z565[i] < 0xFFFF);
        }
        uint16_t got = fb565[32 * W + 32];
        const uint8_t *ref = fb_bgr + (32 * W + 32) * 3;
        TEST_ASSERT(abs((int)(got >> 11) - (int)(ref[2] >> 3)) <= 2);
        TEST_ASSERT(abs((int)((got >> 5) & 63) - (int)(ref[1] >> 2)) <= 2);
        TEST_ASSERT(abs((int)(got & 31) - (int)(ref[0] >> 3)) <= 2);
    }

    /* Steep vertex-color gradient + fog on a solid RGB565 texture must track BGR888 per pixel with zero 16-px banding. */
    static const uint16_t solid_tex[4] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    const canvas2d_image_t solid_img = {
        .pixels = (const uint8_t *)solid_tex, .length = sizeof(solid_tex),
        .width = 2, .height = 2, .format = CANVAS2D_IMAGE_RGB565,
    };
    const canvas2d_color_t grad_cols[4] = {
        {255, 20, 10, 255}, {10, 240, 255, 255}, {20, 80, 255, 255}, {255, 220, 30, 255}
    };
    canvas2d_mesh_t gmesh = qmesh;
    gmesh.colors = grad_cols;
    o = mesh_options();
    canvas2d_mat4_multiply(&o.view_projection, &persp, &pview);
    canvas2d_mat4_rotate(&o.model, 0.55f, 0, 1, 0);
    o.texture = &solid_img;
    o.fog = true;
    o.fog_near = 1.8f;
    o.fog_far = 4.2f;
    o.fog_color = (canvas2d_color_t) {
        90, 110, 150, 255
    };
    memset(z565, 0xFF, sizeof(z565));
    memset(z_bgr, 0xFF, sizeof(z_bgr));
    memset(fb565, 0, sizeof(fb565));
    memset(fb_bgr, 0, sizeof(fb_bgr));
    o.depth = &d565;
    TEST_ASSERT(canvas2d_draw_mesh(c565, &gmesh, &o, &drawn) == ESP_OK && drawn == 2);
    o.depth = &dbgr;
    TEST_ASSERT(canvas2d_draw_mesh(c_bgr, &gmesh, &o, &drawn) == ESP_OK && drawn == 2);
    int grad_lit = 0;
    for (int i = 0; i < W * H; ++i) {
        TEST_ASSERT_EQUAL(z_bgr[i] < 0xFFFF, z565[i] < 0xFFFF);
        if (z_bgr[i] < 0xFFFF) {
            grad_lit++;
            uint16_t got = fb565[i];
            const uint8_t *ref = fb_bgr + i * 3;
            TEST_ASSERT(abs((int)(got >> 11) - (int)(ref[2] >> 3)) <= 2);
            TEST_ASSERT(abs((int)((got >> 5) & 63) - (int)(ref[1] >> 2)) <= 2);
            TEST_ASSERT(abs((int)(got & 31) - (int)(ref[0] >> 3)) <= 2);
        }
    }
    TEST_ASSERT(grad_lit > 200);

    /* Near-plane clipped textured triangle with depth buffer must not drop pixels from z < 0 fixed-point underflow. */
    const float near_pos[] = {-1.2f, -0.8f, 2.0f, 1.2f, -0.8f, 2.0f, 0.0f, 0.9f, 3.2f};
    const float near_uv[] = {0, 0, 1, 0, 0.5f, 1};
    canvas2d_mesh_t nmesh = {
        .positions = near_pos, .uvs = near_uv, .vertex_count = 3,
    };
    o = mesh_options();
    canvas2d_mat4_multiply(&o.view_projection, &persp, &pview);
    o.cull = CANVAS2D_CULL_NONE;
    o.texture = &solid_img;
    memset(z565, 0xFF, sizeof(z565));
    memset(z_bgr, 0xFF, sizeof(z_bgr));
    memset(fb565, 0, sizeof(fb565));
    memset(fb_bgr, 0, sizeof(fb_bgr));
    o.depth = &d565;
    TEST_ASSERT(canvas2d_draw_mesh(c565, &nmesh, &o, &drawn) == ESP_OK && drawn >= 1);
    o.depth = &dbgr;
    TEST_ASSERT(canvas2d_draw_mesh(c_bgr, &nmesh, &o, &drawn) == ESP_OK && drawn >= 1);
    int near_lit = 0;
    for (int i = 0; i < W * H; ++i) {
        TEST_ASSERT_EQUAL(z_bgr[i] < 0xFFFF, z565[i] < 0xFFFF);
        if (z_bgr[i] < 0xFFFF) {
            near_lit++;
        }
    }
    TEST_ASSERT(near_lit > 100);

    /* Flat RGB565 span without depth buffer must fill the quad uniformly. */
    o = mesh_options();
    o.color = (canvas2d_color_t) {
        100, 160, 220, 255
    };
    memset(fb565, 0, sizeof(fb565));
    TEST_ASSERT(canvas2d_draw_mesh(c565, &qmesh, &o, &drawn) == ESP_OK && drawn == 2);
    uint16_t expected_flat = (uint16_t)(((100 >> 3) << 11) | ((160 >> 2) << 5) | (220 >> 3));
    TEST_ASSERT_EQUAL_UINT16(expected_flat, fb565[32 * W + 32]);

    canvas2d_delete(c_bgr);
    canvas2d_delete(c565_ref);
    canvas2d_delete(c565);
}

static void test_vector_font(target_t *t)
{
    char path[FONT_PATH_MAX];
    snprintf(path, sizeof(path), "%s/test_font.ttf", claw_test_runner_root());
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    size_t size = (size_t)(test_font_ttf_end - test_font_ttf_start);
    TEST_ASSERT_EQUAL(size, fwrite(test_font_ttf_start, 1, size, file));
    TEST_ASSERT_EQUAL(0, fclose(file));
    canvas2d_font_handle_t font;
    TEST_ASSERT(canvas2d_font_create(path, &font) == ESP_OK);
    canvas2d_text_options_t options = {.font = font, .font_size = 20, .color = {255, 255, 255, 255}};
    int iw, ih, ww, wh, two_w, two_h;
    TEST_ASSERT(canvas2d_text_measure("iiii", 4, &options, &iw, &ih) == ESP_OK);
    TEST_ASSERT(canvas2d_text_measure("WWWW", 4, &options, &ww, &wh) == ESP_OK);
    TEST_ASSERT(iw * 2 < ww && ih == wh && ih >= 20);
    TEST_ASSERT(canvas2d_text_measure("A\nB", 3, &options, &two_w, &two_h) == ESP_OK && two_h == 2 * ih);
    int ascent, line_height;
    TEST_ASSERT(canvas2d_text_metrics(&options, &ascent, &line_height) == ESP_OK);
    TEST_ASSERT(line_height == ih && ascent > line_height / 2 && ascent < line_height);
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "Ag\xe4\xb8\xad", 5, &options) == ESP_OK);
    int partial = 0;
    for (int i = 0; i < W * H; ++i) {
        partial += t->pixels[i * 3 + 1] > 0 && t->pixels[i * 3 + 1] < 255;
    }
    TEST_ASSERT(partial > 20 && coverage_sum(t) > 60);
    assert_dirty_covers(t);
    options.font_size = CANVAS2D_FONT_VECTOR_MAX_SIZE + 1;
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 0, 0, "A", 1, &options) == ESP_ERR_INVALID_ARG);

    static uint8_t scaled[sizeof(t->pixels)];
    options.font_size = 10;
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 2) == ESP_OK);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 1.5f, 2, "Ag", 2, &options) == ESP_OK);
    memcpy(scaled, t->pixels, sizeof(scaled));
    options.font_size = 20;
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 3, 4, "Ag", 2, &options) == ESP_OK);
    TEST_ASSERT(coverage_sum(t) > 0);
    TEST_ASSERT_EQUAL_MEMORY(t->pixels, scaled, sizeof(scaled));

    /* Glyph outlines follow rotations and non-uniform scales; the ink box turns with them. */
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "Ag", 2, &options) == ESP_OK);
    double upright = coverage_sum(t);
    box_t ink = t->dirty;
    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, W, 0) == ESP_OK && canvas2d_rotate(t->canvas, RAD(90)) == ESP_OK);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "Ag", 2, &options) == ESP_OK);
    assert_near(coverage_sum(t), upright, upright * 0.05);
    TEST_ASSERT(abs(t->dirty.x0 - (W - ink.y1)) <= 1 && abs(t->dirty.x1 - (W - ink.y0)) <= 1);
    TEST_ASSERT(abs(t->dirty.y0 - ink.x0) <= 1 && abs(t->dirty.y1 - ink.x1) <= 1);
    assert_dirty_covers(t);
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 1) == ESP_OK);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 1, 2, "Ag", 2, &options) == ESP_OK);
    assert_near(coverage_sum(t), upright * 2, upright * 0.1);
    TEST_ASSERT(abs((t->dirty.x1 - t->dirty.x0) - 2 * (ink.x1 - ink.x0)) <= 2);
    TEST_ASSERT(abs(t->dirty.y0 - ink.y0) <= 1 && abs(t->dirty.y1 - ink.y1) <= 1);
    target_clear(t);
    TEST_ASSERT(canvas2d_rotate(t->canvas, RAD(30)) == ESP_OK);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "A\xff", 2, &options) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(coverage_sum(t) == 0);
    canvas2d_font_delete(font);

    /* Borrowed read-only memory must render identically without freeing the caller buffer. */
    canvas2d_font_handle_t mem_font = NULL;
    TEST_ASSERT(canvas2d_font_create_memory(test_font_ttf_start, size, &mem_font) == ESP_OK);
    options.font = mem_font;
    options.font_size = 20;
    int mem_w = 0, mem_h = 0;
    TEST_ASSERT(canvas2d_text_measure("Ag\xe4\xb8\xad", 5, &options, &mem_w, &mem_h) == ESP_OK);
    int file_w = 0, file_h = 0;
    TEST_ASSERT(canvas2d_font_create(path, &font) == ESP_OK);
    options.font = font;
    TEST_ASSERT(canvas2d_text_measure("Ag\xe4\xb8\xad", 5, &options, &file_w, &file_h) == ESP_OK);
    TEST_ASSERT(mem_w == file_w && mem_h == file_h);
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "Ag\xe4\xb8\xad", 5, &options) == ESP_OK);
    static uint8_t file_pixels[sizeof(t->pixels)];
    memcpy(file_pixels, t->pixels, sizeof(file_pixels));
    options.font = mem_font;
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 2, 2, "Ag\xe4\xb8\xad", 5, &options) == ESP_OK);
    TEST_ASSERT_EQUAL_MEMORY(file_pixels, t->pixels, sizeof(file_pixels));
    canvas2d_font_delete(mem_font);
    canvas2d_font_delete(font);

    /* Minimal DFN1 bitmap font loaded from borrowed memory, plus invalid input checks. */
    static const uint8_t dfn_a[] = {
        'D', 'F', 'N', '1',
        7, 0, 0, 0, 6, 0, 0, 0,
        1, 0, 0, 0, 65, 0, 0, 0,
        65, 0, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0, 5, 0, 7, 0,
        0x70, 0x88, 0x88, 0xF8, 0x88, 0x88, 0x88,
    };
    canvas2d_font_handle_t dfn_font = NULL;
    TEST_ASSERT(canvas2d_font_create_memory(dfn_a, sizeof(dfn_a), &dfn_font) == ESP_OK);
    canvas2d_text_options_t dfn_opts = {.font = dfn_font, .font_size = 7, .color = {255, 255, 255, 255}};
    int dw = 0, dh = 0;
    TEST_ASSERT(canvas2d_text_measure("A", 1, &dfn_opts, &dw, &dh) == ESP_OK && dw == 6 && dh == 7);
    target_clear(t);
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 1, 1, "A", 1, &dfn_opts) == ESP_OK && coverage_sum(t) > 0);
    canvas2d_font_delete(dfn_font);
    TEST_ASSERT(canvas2d_font_create_memory(NULL, sizeof(dfn_a), &dfn_font) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_font_create_memory(dfn_a, sizeof(dfn_a), NULL) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_font_create_memory(dfn_a, sizeof(dfn_a) - 1, &dfn_font) == ESP_ERR_INVALID_SIZE);
}

/* Draws one scene with every user coordinate and size multiplied by k. */
static void draw_scale_scene(canvas2d_handle_t c, canvas2d_path_handle_t path, float k)
{
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = (canvas2d_color_t) {
        200, 120, 40, 200
    };
    paint.width = 1.5f * k;
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_round_rect(c, 1 * k, 1 * k, 9 * k, 6 * k, 2 * k, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_stroke_round_rect(c, 12 * k, 1 * k, 8 * k, 6 * k, 1.5f * k, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_stroke_circle(c, 4 * k, 12 * k, 3 * k, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_arc(c, 12 * k, 12 * k, 3.5f * k, RAD(20), RAD(250), &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_line(c, 17 * k, 9 * k, 24 * k, 15 * k, &paint));
    const float triangle[] = {1 * k, 17 * k, 8 * k, 18 * k, 3 * k, 24 * k};
    TEST_ASSERT(canvas2d_fill_polygon(c, triangle, 3, &paint) == ESP_OK);
    canvas2d_path_reset(path);
    TEST_ASSERT(canvas2d_path_move_to(path, 10 * k, 17 * k) == ESP_OK);
    TEST_ASSERT(canvas2d_path_line_to(path, 16 * k, 19 * k) == ESP_OK);
    TEST_ASSERT(canvas2d_path_line_to(path, 11 * k, 24 * k) == ESP_OK);
    canvas2d_path_close(path);
    TEST_ASSERT(canvas2d_stroke_path(c, path, &paint) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_shadow(c, 18 * k, 18 * k, 5 * k, 4 * k, 1 * k, 3 * k, &paint));

    canvas2d_gradient_t gradient;
    const canvas2d_stop_t stops[] = {{0.0f, {255, 0, 0, 255}}, {1.0f, {0, 0, 255, 255}}};
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradient, 1 * k, 0, 9 * k, 0, stops, 2) == ESP_OK);
    paint.gradient = &gradient;
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(c, 1 * k, 25 * k, 8 * k, 2 * k, &paint));
    TEST_ASSERT(canvas2d_gradient_init_radial(&gradient, 14 * k, 26 * k, 3 * k, stops, 2) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(c, 14 * k, 26 * k, 3 * k, &paint));
    paint.gradient = NULL;

    TEST_ASSERT(canvas2d_save(c) == ESP_OK);
    TEST_ASSERT(canvas2d_clip(c, 19.5f * k, 23 * k, 4 * k, 3 * k) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(c, 21 * k, 25 * k, 5 * k, &paint));
    TEST_ASSERT(canvas2d_restore(c) == ESP_OK);

    canvas2d_text_options_t text = {.font_size = (int)(8 * k), .color = {255, 255, 255, 255}};
    TEST_ASSERT(canvas2d_text_draw(c, 22 * k, 1 * k, "Hi", 2, &text) == ESP_OK);

    const uint8_t rgb[] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    canvas2d_image_t image = {.pixels = rgb, .length = sizeof(rgb), .width = 2, .height = 2, .format = CANVAS2D_IMAGE_RGB888};
    canvas2d_image_options_t place = {.width = 3 * k, .height = 3 * k, .opacity = 255};
    TEST_ASSERT(canvas2d_draw_image(c, 23 * k, 8 * k, &image, &place) == ESP_OK);
    canvas2d_transform_options_t sprite = {
        .transform = {.a = 1.5f * k, .b = 0.5f * k, .c = -0.5f * k, .d = 1.5f * k, .e = 25 * k, .f = 13 * k},
        .opacity = 255, .smooth = true,
    };
    TEST_ASSERT(canvas2d_draw_image_transformed(c, &image, &sprite) == ESP_OK);
}

/* Drawing in user units under scale(2) must match drawing with every coordinate and size doubled. */
static void test_scale(target_t *t)
{
    static target_t doubled;
    target_init(&doubled, CANVAS2D_FORMAT_BGR888);
    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);

    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, 3, 5) == ESP_OK);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 2) == ESP_OK);
    TEST_ASSERT(canvas2d_translate(t->canvas, 1, 1) == ESP_OK);
    draw_scale_scene(t->canvas, path, 1);
    target_clear(&doubled);
    TEST_ASSERT(canvas2d_translate(doubled.canvas, 5, 7) == ESP_OK);
    draw_scale_scene(doubled.canvas, path, 2);
    TEST_ASSERT(coverage_sum(t) > 0);
    TEST_ASSERT_EQUAL_MEMORY(doubled.pixels, t->pixels, sizeof(t->pixels));
    TEST_ASSERT(memcmp(&doubled.dirty, &t->dirty, sizeof(t->dirty)) == 0);

    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    target_clear(t);
    TEST_ASSERT(canvas2d_save(t->canvas) == ESP_OK);
    TEST_ASSERT(canvas2d_scale(t->canvas, 4, 4) == ESP_OK);
    TEST_ASSERT(canvas2d_restore(t->canvas) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 0, 0, 2, 2, &paint));
    assert_near(coverage_sum(t), 4, 0);
    TEST_ASSERT(canvas2d_scale(t->canvas, 0, 1) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_scale(t->canvas, 1, NAN) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_scale(t->canvas, CANVAS2D_SCALE_MAX * 2, 1) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_scale(t->canvas, 4, 4) == ESP_OK);
    canvas2d_text_options_t text = {.font_size = CANVAS2D_FONT_MAX_SIZE / 2, .color = {255, 255, 255, 255}};
    TEST_ASSERT(canvas2d_text_draw(t->canvas, 0, 0, "A", 1, &text) == ESP_ERR_INVALID_ARG);

    canvas2d_path_delete(path);
    canvas2d_delete(doubled.canvas);
}

static void assert_same_target(const target_t *a, const target_t *b)
{
    static const uint8_t blank[sizeof(a->pixels)];
    TEST_ASSERT(memcmp(a->pixels, blank, sizeof(blank)) != 0);
    TEST_ASSERT_EQUAL_MEMORY(b->pixels, a->pixels, sizeof(a->pixels));
    TEST_ASSERT(memcmp(&a->dirty, &b->dirty, sizeof(a->dirty)) == 0);
}

/* Rotations, mirrors and non-uniform scales against shapes drawn directly in device pixels. */
static void test_transform(target_t *t)
{
    static target_t ref;
    target_init(&ref, CANVAS2D_FORMAT_BGR888);
    canvas2d_path_handle_t path;
    TEST_ASSERT(canvas2d_path_create(NULL, &path) == ESP_OK);
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();

    /* Composed transforms that end up uniform, or back at identity, keep the analytic output exactly. */
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 1) == ESP_OK && canvas2d_scale(t->canvas, 1, 2) == ESP_OK);
    draw_scale_scene(t->canvas, path, 1);
    target_clear(&ref);
    TEST_ASSERT(canvas2d_scale(ref.canvas, 2, 2) == ESP_OK);
    draw_scale_scene(ref.canvas, path, 1);
    assert_same_target(t, &ref);
    target_clear(t);
    TEST_ASSERT(canvas2d_rotate(t->canvas, RAD(90)) == ESP_OK && canvas2d_rotate(t->canvas, RAD(-450)) == ESP_OK);
    draw_scale_scene(t->canvas, path, 2);
    target_clear(&ref);
    draw_scale_scene(ref.canvas, path, 2);
    assert_same_target(t, &ref);

    /* A quarter turn and a mirror map pixel-aligned rectangles onto pixel-aligned rectangles. */
    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, W, 0) == ESP_OK && canvas2d_rotate(t->canvas, RAD(90)) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 4, 6, 10, 20, &paint));
    target_clear(&ref);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(ref.canvas, W - 26, 4, 20, 10, &paint));
    assert_same_target(t, &ref);
    paint.width = 2;
    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, W, 0) == ESP_OK && canvas2d_scale(t->canvas, -1, 1) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_stroke_round_rect(t->canvas, 4, 6, 30, 20, 0, &paint));
    target_clear(&ref);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_stroke_round_rect(ref.canvas, W - 34, 6, 30, 20, 0, &paint));
    assert_same_target(t, &ref);

    /* Stroke widths follow the transform: a unit-wide line under scale(1, 4) is four pixels tall. */
    paint.width = 1;
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 1, 4) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_line(t->canvas, 8, 4, 56, 4, &paint));
    assert_near(coverage_sum(t), 48 * 4, 0.5);
    TEST_ASSERT(t->dirty.x0 == 8 && t->dirty.x1 == 56 && t->dirty.y0 == 14 && t->dirty.y1 == 18);
    target_clear(&ref);
    TEST_ASSERT(canvas2d_scale(ref.canvas, 1, 4) == ESP_OK);
    canvas2d_path_reset(path);
    TEST_ASSERT(canvas2d_path_move_to(path, 8, 4) == ESP_OK && canvas2d_path_line_to(path, 56, 4) == ESP_OK);
    TEST_ASSERT(canvas2d_stroke_path(ref.canvas, path, &paint) == ESP_OK);
    assert_same_target(t, &ref);
    canvas2d_path_reset(path);

    /* Outlines stay within the flattening tolerance of the analytic shapes. */
    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, 31.3f, 30.7f) == ESP_OK && canvas2d_rotate(t->canvas, RAD(37)) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(t->canvas, 0, 0, 17, &paint));
    target_clear(&ref);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(ref.canvas, 31.3f, 30.7f, 17, &paint));
    assert_near(coverage_sum(t), PI_F * 17 * 17, 2 * PI_F * 17 * CANVAS2D_PATH_TOLERANCE);
    for (int i = 0; i < W * H; ++i) {
        TEST_ASSERT(abs(t->pixels[i * 3 + 1] - ref.pixels[i * 3 + 1]) <= 64);
    }
    paint.width = 6;
    paint.cap = CANVAS2D_CAP_ROUND;
    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, 32, 32) == ESP_OK && canvas2d_rotate(t->canvas, RAD(90)) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_arc(t->canvas, 0, 0, 20, RAD(-60), RAD(120), &paint));
    target_clear(&ref);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_arc(ref.canvas, 32, 32, 20, RAD(30), RAD(210), &paint));
    assert_near(coverage_sum(t), coverage_sum(&ref), 2 * PI_F * 23 * CANVAS2D_PATH_TOLERANCE);
    paint.cap = CANVAS2D_CAP_BUTT;
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 1) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_circle(t->canvas, 16, 30, 8, &paint));
    assert_near(coverage_sum(t), PI_F * 16 * 8, 2 * PI_F * 16 * CANVAS2D_PATH_TOLERANCE);
    TEST_ASSERT(t->dirty.x0 == 16 && t->dirty.x1 == 48 && t->dirty.y0 == 22 && t->dirty.y1 == 38);

    /* Gradients follow the transform: a rotated horizontal ramp equals a vertical one. */
    canvas2d_gradient_t gradient;
    const canvas2d_stop_t stops[] = {{0.0f, {255, 0, 0, 255}}, {1.0f, {0, 0, 255, 255}}};
    paint.gradient = &gradient;
    target_clear(t);
    TEST_ASSERT(canvas2d_translate(t->canvas, W, 0) == ESP_OK && canvas2d_rotate(t->canvas, RAD(90)) == ESP_OK);
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradient, 8, 0, 56, 0, stops, 2) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 0, 0, H, W, &paint));
    target_clear(&ref);
    TEST_ASSERT(canvas2d_gradient_init_linear(&gradient, 0, 8, 0, 56, stops, 2) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(ref.canvas, 0, 0, W, H, &paint));
    assert_same_target(t, &ref);
    /* Under scale(2, 1) a radial gradient is an ellipse: 20 pixels across matches 10 pixels down. */
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 1) == ESP_OK);
    TEST_ASSERT(canvas2d_gradient_init_radial(&gradient, 16.25f, 32.5f, 12, stops, 2) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 0, 0, W, H, &paint));
    const uint8_t *across = &t->pixels[(32 * W + 52) * 3], *down = &t->pixels[(42 * W + 32) * 3];
    TEST_ASSERT_EQUAL_MEMORY(across, down, 3);
    TEST_ASSERT(memcmp(across, &t->pixels[(32 * W + 32) * 3], 3) != 0);
    paint.gradient = NULL;

    /* transform() applies before the current matrix; clear_rect replaces pixels and keeps the clip. */
    target_clear(t);
    canvas2d_affine_t m = {.a = 1, .d = 1, .e = 10, .f = 4};
    TEST_ASSERT(canvas2d_set_transform(t->canvas, &m) == ESP_OK);
    TEST_ASSERT(canvas2d_transform(t->canvas, &(canvas2d_affine_t) {
        .a = 2, .d = 2, .e = 1, .f = 1
    }) == ESP_OK);
    TEST_ASSERT(canvas2d_get_transform(t->canvas, &m) == ESP_OK);
    TEST_ASSERT(m.a == 2 && m.b == 0 && m.c == 0 && m.d == 2 && m.e == 11 && m.f == 5);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 0, 0, 8, 8, &paint));
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_clear_rect(t->canvas, 4, 4, -4, -4, (canvas2d_color_t) {
        0, 0, 0, 255
    }));
    assert_near(coverage_sum(t), 16 * 16 - 8 * 8, 0.5);
    TEST_ASSERT(cov(t, 18, 12) == 0 && cov(t, 19, 12) == 255);
    TEST_ASSERT_EQUAL(ESP_OK, canvas2d_fill_rect(t->canvas, 0, 0, 1, 1, &paint));
    TEST_ASSERT(cov(t, 11, 5) == 255);
    m.a = 0;
    TEST_ASSERT(canvas2d_set_transform(t->canvas, &m) == ESP_ERR_INVALID_ARG);

    /* Features that need axis-aligned or uniform transforms refuse others instead of drawing them wrongly. */
    target_clear(t);
    TEST_ASSERT(canvas2d_scale(t->canvas, 2, 1) == ESP_OK);
    TEST_ASSERT(canvas2d_clip(t->canvas, 2, 2, 8, 8) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, canvas2d_fill_shadow(t->canvas, 4, 4, 8, 8, 2, 4, &paint));
    TEST_ASSERT(canvas2d_rotate(t->canvas, RAD(90)) == ESP_OK);
    TEST_ASSERT(canvas2d_clip(t->canvas, 2, -10, 8, 8) == ESP_OK);
    TEST_ASSERT(canvas2d_rotate(t->canvas, RAD(30)) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, canvas2d_clip(t->canvas, 2, 2, 8, 8));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, canvas2d_clear_rect(t->canvas, 2, 2, 8, 8, (canvas2d_color_t) {
        0
    }));
    canvas2d_text_options_t text = {.font_size = 12, .color = {255, 255, 255, 255}};
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, canvas2d_text_draw(t->canvas, 0, 0, "A", 1, &text));
    const float triangle[] = {-0.5f, -0.5f, 0, 0.5f, -0.5f, 0, 0, 0.5f, 0};
    const uint16_t indices[] = {0, 1, 2};
    canvas2d_mesh_t mesh = {.positions = triangle, .vertex_count = 3, .indices = indices, .index_count = 3};
    canvas2d_mesh_options_t o = mesh_options();
    TEST_ASSERT(canvas2d_draw_mesh(t->canvas, &mesh, &o, NULL) == ESP_OK);
    o.viewport[2] = o.viewport[3] = 16;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, canvas2d_draw_mesh(t->canvas, &mesh, &o, NULL));

    TEST_ASSERT(canvas2d_rotate(t->canvas, NAN) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(canvas2d_scale(t->canvas, 1.0f / 2048, 1.0f / 2048) == ESP_ERR_INVALID_ARG);
    canvas2d_path_delete(path);
    canvas2d_delete(ref.canvas);
}

static target_t s_target;

static void run_on_target(void (*test)(target_t *t))
{
    target_init(&s_target, CANVAS2D_FORMAT_BGR888);
    test(&s_target);
    canvas2d_delete(s_target.canvas);
}

TEST_CASE("canvas2d fills cover the exact shape area", "[canvas2d]")
{
    run_on_target(test_area);
}

TEST_CASE("canvas2d convex and scanline rasterizers agree", "[canvas2d]")
{
    run_on_target(test_raster_paths_agree);
}

TEST_CASE("canvas2d nonzero and even-odd fill rules", "[canvas2d]")
{
    run_on_target(test_nonzero);
}

TEST_CASE("canvas2d paths fill up to the point limit", "[canvas2d]")
{
    test_path_limit();
}

TEST_CASE("canvas2d strokes blend each pixel once", "[canvas2d]")
{
    run_on_target(test_stroke_union);
}

TEST_CASE("canvas2d stroke caps and closed-shape geometry", "[canvas2d]")
{
    run_on_target(test_stroke_geometry);
}

TEST_CASE("canvas2d clip and state stack", "[canvas2d]")
{
    run_on_target(test_clip_and_state);
}

TEST_CASE("canvas2d scale matches doubled coordinates", "[canvas2d]")
{
    run_on_target(test_scale);
}

TEST_CASE("canvas2d rotation, mirroring and non-uniform scale", "[canvas2d]")
{
    run_on_target(test_transform);
}

TEST_CASE("canvas2d aliased drawing", "[canvas2d]")
{
    run_on_target(test_aliased);
}

TEST_CASE("canvas2d gradients", "[canvas2d]")
{
    run_on_target(test_gradient);
}

TEST_CASE("canvas2d builtin text and images", "[canvas2d]")
{
    run_on_target(test_text_and_image);
}

TEST_CASE("canvas2d transformed images sample every source format", "[canvas2d]")
{
    run_on_target(test_transformed_image);
}

TEST_CASE("canvas2d shadows", "[canvas2d]")
{
    run_on_target(test_shadow);
}

TEST_CASE("canvas2d meshes", "[canvas2d]")
{
    run_on_target(test_mesh);
}

TEST_CASE("canvas2d vector fonts", "[canvas2d]")
{
    run_on_target(test_vector_font);
}

TEST_CASE("canvas2d RGB565 runs match the exact blend", "[canvas2d]")
{
    test_rgb565_runs();
}

TEST_CASE("canvas2d layers composite like direct drawing", "[canvas2d]")
{
    test_layers();
}

TEST_CASE("canvas2d RGB565 scaled image rows", "[canvas2d]")
{
    test_scaled_rgb565();
}

TEST_CASE("canvas2d RGB565 gradients track 24-bit targets", "[canvas2d]")
{
    test_gradient_rgb565();
}

TEST_CASE("canvas2d accelerator copies only exact blits", "[canvas2d]")
{
    test_accel_copy();
}
