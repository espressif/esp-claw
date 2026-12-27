/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lobster_playback.h"

#define LOBSTER_US_PER_SECOND INT64_C(1000000)
#define LOBSTER_HELLO_MIN_SECONDS 20
#define LOBSTER_HELLO_MAX_SECONDS 45
#define LOBSTER_HELLO_DURATION_US INT64_C(1900000)
#define LOBSTER_RESULT_DURATION_US INT64_C(1750000)
#define LOBSTER_RESULT_FRESHNESS_US INT64_C(2000000)

static const lobster_caption_t result_captions[] = {
    [SYSTEM_UI_AGENT_RESULT_SUCCEEDED] = LOBSTER_CAPTION_SUCCEEDED,
    [SYSTEM_UI_AGENT_RESULT_FAILED] = LOBSTER_CAPTION_FAILED,
    [SYSTEM_UI_AGENT_RESULT_CANCELLED] = LOBSTER_CAPTION_CANCELLED,
    [SYSTEM_UI_AGENT_RESULT_INTERRUPTED] = LOBSTER_CAPTION_INTERRUPTED,
};

static void play(lobster_playback_t *playback, lobster_pose_t pose, lobster_caption_t caption, int64_t now_us)
{
    playback->pose = pose;
    playback->caption = caption;
    playback->started_at_us = now_us;
    playback->hello_at_us = 0;
    playback->effect_until_us = 0;
}

void lobster_playback_update(lobster_playback_t *playback, const system_ui_agent_activity_t *activity,
                             int64_t now_us, uint32_t (*random_value)(void))
{
    if (!playback->visible) {
        // Consume the snapshot's completion on entry, including after a screen reload.
        *playback = (lobster_playback_t) {
            .visible = true,
            .completion_seq = activity->completion_seq,
            .started_at_us = now_us,
        };
    }
    bool new_result = playback->completion_seq != activity->completion_seq;
    playback->completion_seq = activity->completion_seq;

    if (activity->phase != SYSTEM_UI_AGENT_IDLE) {
        lobster_caption_t caption = LOBSTER_CAPTION_NOT_READY;
        lobster_pose_t pose = LOBSTER_IDLE;
        if (activity->phase == SYSTEM_UI_AGENT_WORKING) {
            pose = LOBSTER_WORK;
            caption = LOBSTER_CAPTION_WORKING;
        } else if (activity->phase == SYSTEM_UI_AGENT_WAITING) {
            caption = LOBSTER_CAPTION_WAITING;
        }
        if (playback->caption != caption) {
            play(playback, pose, caption, now_us);
        }
        return;
    }

    unsigned result = activity->last_result;
    if (new_result && result > SYSTEM_UI_AGENT_RESULT_NONE &&
            result < sizeof(result_captions) / sizeof(result_captions[0]) &&
            activity->completed_at_us <= now_us &&
            now_us - activity->completed_at_us <= LOBSTER_RESULT_FRESHNESS_US) {
        lobster_pose_t pose = result == SYSTEM_UI_AGENT_RESULT_SUCCEEDED ? LOBSTER_HAPPY : LOBSTER_IDLE;
        play(playback, pose, result_captions[result], now_us);
        playback->effect_until_us = now_us + LOBSTER_RESULT_DURATION_US;
        return;
    }

    if (now_us < playback->effect_until_us &&
            (playback->pose == LOBSTER_HELLO || result != SYSTEM_UI_AGENT_RESULT_NONE)) {
        return;
    }
    if (playback->pose != LOBSTER_IDLE || playback->caption != LOBSTER_CAPTION_IDLE) {
        play(playback, LOBSTER_IDLE, LOBSTER_CAPTION_IDLE, now_us);
    }
    // Caption-only layouts do not schedule idle gestures.
    if (!random_value) {
        playback->hello_at_us = 0;
        return;
    }
    if (playback->hello_at_us == 0) {
        unsigned range = LOBSTER_HELLO_MAX_SECONDS - LOBSTER_HELLO_MIN_SECONDS + 1;
        unsigned delay_seconds = LOBSTER_HELLO_MIN_SECONDS + random_value() % range;
        playback->hello_at_us = now_us + delay_seconds * LOBSTER_US_PER_SECOND;
    } else if (now_us >= playback->hello_at_us) {
        play(playback, LOBSTER_HELLO, LOBSTER_CAPTION_IDLE, now_us);
        playback->effect_until_us = now_us + LOBSTER_HELLO_DURATION_US;
    }
}
