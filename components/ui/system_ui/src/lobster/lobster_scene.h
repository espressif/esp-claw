/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOBSTER_SURFACE_WIDTH 160
#define LOBSTER_SURFACE_HEIGHT 152
#define LOBSTER_SURFACE_PIXELS (LOBSTER_SURFACE_WIDTH * LOBSTER_SURFACE_HEIGHT)
#define LOBSTER_CROP_X 44
#define LOBSTER_CROP_Y 16

typedef enum {
    LOBSTER_IDLE,
    LOBSTER_HELLO,
    LOBSTER_WORK,
    LOBSTER_HAPPY,
    LOBSTER_POSE_COUNT,
} lobster_pose_t;

typedef struct lobster_scene lobster_scene_t;

/* The caller owns the native-endian RGB565 buffer and serializes rendering. */
lobster_scene_t *lobster_scene_create(void);
void lobster_scene_destroy(lobster_scene_t *scene);
bool lobster_scene_is_blinking(float seconds);
bool lobster_scene_render(lobster_scene_t *scene, uint16_t *pixels, size_t count,
                          lobster_pose_t state, float seconds);
