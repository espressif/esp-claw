/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "lobster_scene.h"
#include "system_ui_types.h"

typedef enum {
    LOBSTER_CAPTION_NOT_READY,
    LOBSTER_CAPTION_IDLE,
    LOBSTER_CAPTION_WORKING,
    LOBSTER_CAPTION_WAITING,
    LOBSTER_CAPTION_SUCCEEDED,
    LOBSTER_CAPTION_FAILED,
    LOBSTER_CAPTION_CANCELLED,
    LOBSTER_CAPTION_INTERRUPTED,
} lobster_caption_t;

typedef struct {
    bool visible;
    lobster_pose_t pose;
    lobster_caption_t caption;
    uint32_t completion_seq;
    int64_t started_at_us;
    int64_t hello_at_us;
    int64_t effect_until_us;
} lobster_playback_t;

void lobster_playback_update(lobster_playback_t *playback, const system_ui_agent_activity_t *activity,
                             int64_t now_us, uint32_t (*random_value)(void));
