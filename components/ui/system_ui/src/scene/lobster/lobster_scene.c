/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lobster_scene.h"
#include "lobster_raster.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TAU 6.28318530718f
#define BLINK_PERIOD_S 4.9f
#define BLINK_OFFSET_S 0.9f
#define BLINK_DURATION_S 0.16f

struct lobster_scene {
    lobster_raster_t raster;
    const uint8_t *attachment;
    bool hide_antennae;
};
typedef struct {
    float y, tilt, sx, sy, far, near, head, mid, tip;
    float antenna_l, antenna_r, gaze_x, gaze_y, eye, feet, near_x, near_y, sparkle;
} pose_t;

static float wave(float t, float period, float phase)
{
    return sinf(t * TAU / period + phase);
}

static float limit(float x, float lo, float hi)
{
    return fminf(hi, fmaxf(lo, x));
}

static float blink_time(float seconds)
{
    return fmodf(seconds + BLINK_OFFSET_S, BLINK_PERIOD_S);
}

bool lobster_scene_is_blinking(float seconds)
{
    return blink_time(seconds) < BLINK_DURATION_S;
}

static pose_t pose(lobster_pose_t state, float t)
{
    pose_t p = {
        .y = wave(t, 3.4f, 0) * 6, .tilt = wave(t, 6, 0) * 0.6f,
        .sx = 1 + wave(t, 3.4f, 0) * 0.008f, .sy = 1 + wave(t, 3.4f, 0) * 0.012f,
                                      .far = wave(t, 4.2f, 0.5f) * 2, .near = wave(t, 4.6f, 1.7f) * 2,
                                      .head = wave(t, 3.4f, 0.2f) * 1.5f, .mid = wave(t, 3.4f, -0.1f) * 2.2f,
                                      .tip = wave(t, 3.4f, -0.5f) * 3,
                                      .antenna_l = wave(t, 3.1f, 0) * 2.6f, .antenna_r = wave(t, 3.8f, 1.1f) * 2.8f,
                                      .gaze_x = -2, .eye = 1,
    };
    switch (state) {
    case LOBSTER_HELLO: {
        float amount = t < 0.25f ? t / 0.25f : t < 1.5f ? 1 : limit((1.9f - t) / 0.4f, 0, 1);
        p.near = amount * (43 + 13 * wave(t, 0.5f, 0));
        p.near_y = -15 * amount;
        p.far = 5 * amount;
        p.tilt -= 4 * amount;
        p.tip += amount * 7 * wave(t, 0.8f, 0);
        p.gaze_x = 4;
        break;
    }
    case LOBSTER_WORK:
        p.tilt = -6;
        p.y = wave(t, 0.55f, 0) * 10;
        p.far = wave(t, 0.95f, 0) * 10 + 3;
        p.near = wave(t, 0.95f, 3.14159f) * 12 + 8;
        p.feet = 1;
        p.head = wave(t, 1.1f, 0) * 3;
        p.mid = wave(t, 1.1f, -0.3f) * 4;
        p.tip = wave(t, 1.1f, -0.6f) * 7;
        p.eye = 0.87f;
        p.gaze_x = -7;
        p.gaze_y = 6;
        break;
    case LOBSTER_HAPPY:
        if (t < 0.18f) {
            float a = sinf(t / 0.18f * TAU / 4);
            p.y = a * 28;
            p.sx = 1 + 0.045f * a;
            p.sy = 1 - 0.065f * a;
        } else if (t < 1.35f) {
            float q = (t - 0.18f) / 1.17f, a = sinf(q * TAU / 2);
            p.y = -118 * a;
            p.near = 52 * a;
            p.far = 25 * a;
            p.tip = 15 * sinf(q * TAU);
            p.sx = 1 - 0.025f * a;
            p.sy = 1 + 0.04f * a;
            p.eye = 1 - 0.45f * a;
            p.sparkle = a;
        } else if (t < 1.75f) {
            float a = sinf((t - 1.35f) / 0.4f * TAU / 2);
            p.y = a * 18;
            p.sx = 1 + a * 0.035f;
            p.sy = 1 - a * 0.04f;
        }
        break;
    default: break;
    }
    float blink = blink_time(t);
    if (blink < BLINK_DURATION_S) {
        p.eye *= 1 - sinf(blink / BLINK_DURATION_S * TAU / 2) * 0.96f;
    }
    return p;
}

static lobster_matrix_t part(lobster_matrix_t parent, float x, float y, float angle, float dx, float dy)
{
    return lobster_compose(parent, lobster_matrix(x, y, angle, dx, dy, 1, 1));
}

static void draw_character(lobster_scene_t *scene, lobster_pose_t state, float t)
{
    lobster_raster_t *r = &scene->raster;
    const float ui = 0.5f, scale = 0.24f * ui;
    uint16_t body = lobster_rgb(255, 64, 46), red = lobster_rgb(253, 43, 39);
    uint16_t outline = lobster_rgb(81, 30, 30), warm = lobster_rgb(255, 159, 49);
    uint16_t white = lobster_rgb(255, 255, 255);
    uint16_t ink = lobster_rgb(27, 27, 27);
    pose_t p = pose(state, t);
    // Crop the reference scene around all four poses before display scaling.
    lobster_matrix_t base = {
        scale, 0, 0, scale, 26.4f * ui - LOBSTER_CROP_X, -32 * ui - LOBSTER_CROP_Y
    };
    if (r->alpha) {
        // Leave clearance for the head attachment and foreground.
        const float scene_scale = 0.103f;
        base = (lobster_matrix_t) {
            scene_scale, 0, 0, scene_scale, LOBSTER_SURFACE_WIDTH / 2 - 905 * scene_scale, -6
        };
    }
    lobster_matrix_t world = lobster_compose(base, lobster_matrix(905, 970, p.tilt, 0, p.y, p.sx, p.sy));
    lobster_raster_ellipse(r, base, 905, 1460, 270 + fminf(p.y, 0) * 0.35f, 20,
                           r->alpha ? 0 : body, 0, 0, r->alpha ? 80 : 28);
    lobster_matrix_t tip = part(world, 1245, 568, p.tip, 0, 0);
    lobster_raster_mesh(r, &lobster_tail_tip, tip, body, outline, 1.4f * ui, 256);
    lobster_raster_mesh(r, &lobster_stripe_0, tip, lobster_rgb(230, 0, 44), 0, 0, 256);
    lobster_raster_mesh(r, &lobster_stripe_1, tip, lobster_rgb(230, 0, 44), 0, 0, 256);
    lobster_raster_mesh(r, &lobster_tail_head, part(world, 1110, 860, p.head, 0, 0), red, outline, 0.8f * ui, 256);
    lobster_raster_mesh(r, &lobster_tail_mid, part(world, 1200, 780, p.mid, 0, 0), red, outline, 0.8f * ui, 256);
    lobster_raster_mesh(r, &lobster_far_claw, part(world, 645, 965, p.far, 0, 0), red, outline, 1.4f * ui, 256);
    const float foot_x[3] = {1145.28f, 1192.56f, 1213.04f};
    const float foot_y[3] = {1143.86f, 1086.3f, 1015.82f};
    for (unsigned i = 0; i < 3; ++i) {
        float dy = p.feet * wave(t, 0.55f, i * 2.1f) * 13;
        lobster_raster_ellipse(r, world, foot_x[i], foot_y[i] + dy, 27.29f, 27.29f, red, outline, 1.4f * ui, 256);
    }
    lobster_raster_ellipse(r, world, 905.71f, 940.82f, 271.17f, 271.17f, body, outline, 1.4f * ui, 256);
    if (!scene->hide_antennae) {
        lobster_raster_mesh(r, &lobster_antenna_left, part(world, 769, 763, p.antenna_l, 0, 0), warm, outline, 1.4f * ui, 256);
        lobster_raster_mesh(r, &lobster_antenna_right, part(world, 916, 767, p.antenna_r, 0, 0), warm, outline, 1.4f * ui, 256);
    }
    if (scene->attachment) {
        // Map the attachment canvas to the same head transform as the eyes.
        const lobster_matrix_t anchor = {10, 0, 0, 10, 450, 300};
        lobster_raster_attachment(r, lobster_compose(world, anchor), scene->attachment);
    }
    for (unsigned i = 0; i < 2; ++i) {
        float x = i ? 889.33f : 729.97f, y = 774.56f;
        lobster_matrix_t eyes = lobster_compose(world, lobster_matrix(x, y, 0, 0, 0, 1, fmaxf(p.eye, 0.04f)));
        lobster_raster_ellipse(r, eyes, x, y, 61.13f, 88.09f, white, 0, 0, 256);
        lobster_raster_ellipse(r, eyes, x + p.gaze_x, y + p.gaze_y, 48.0f, 72.0f, ink, 0, 0, 256);
        lobster_raster_ellipse(r, eyes, x + p.gaze_x - 28, y + p.gaze_y - 34, 12, 12, white, 0, 0, 256);
    }
    lobster_raster_mesh(r, &lobster_near_claw, part(world, 990, 1110, p.near, p.near_x, p.near_y), red, outline, 1.4f * ui, 256);
    if (p.sparkle > 0.15f) {
        for (unsigned i = 0; i < 10; ++i) {
            float angle = i * TAU / 10, radius = 325 + p.sparkle * 160;
            lobster_raster_ellipse(r, base, 905 + cosf(angle) * radius, 860 + sinf(angle) * radius,
                                   7 + i % 3 * 3, 7 + i % 3 * 3, i % 2 ? warm : outline, 0, 0,
                                   (unsigned)((p.sparkle - 0.15f) * 190));
        }
    }
}

lobster_scene_t *lobster_scene_create(void)
{
    lobster_scene_t *scene = calloc(1, sizeof(*scene));
    if (scene) {
        scene->raster.width = LOBSTER_SURFACE_WIDTH;
        scene->raster.height = LOBSTER_SURFACE_HEIGHT;
    }
    return scene;
}

void lobster_scene_destroy(lobster_scene_t *scene)
{
    free(scene);
}

void lobster_scene_set_artwork(lobster_scene_t *scene, uint8_t *alpha, const uint8_t *attachment, bool hide_antennae)
{
    if (!scene) {
        return;
    }
    scene->raster.alpha = alpha;
    scene->attachment = attachment;
    scene->hide_antennae = hide_antennae;
}

bool lobster_scene_render(lobster_scene_t *scene, uint16_t *pixels, size_t count,
                          lobster_pose_t state, float seconds)
{
    if (!scene || !pixels || count < LOBSTER_SURFACE_PIXELS ||
            (unsigned)state >= LOBSTER_POSE_COUNT ||
            !isfinite(seconds) || seconds < 0) {
        return false;
    }

    lobster_raster_t *r = &scene->raster;
    r->pixels = pixels;
    if (r->alpha) {
        // Let LVGL composite the sprite over the actual backdrop, even at fractional scales.
        memset(r->alpha, 0, LOBSTER_SURFACE_PIXELS);
    } else {
        lobster_raster_clear(r, 0);
    }
    draw_character(scene, state, seconds);
    return true;
}
