/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_service_input.h"

#include <string.h>

#define DISPLAY_SERVICE_EXIT_GESTURE_EDGE_HEIGHT_PCT 3
#define DISPLAY_SERVICE_EXIT_GESTURE_MIN_DY_PCT 30
#define DISPLAY_SERVICE_EXIT_GESTURE_MAX_DX_PCT 15
/* Exceed esp_lv_adapter's TOUCH_READ_RETRY_LIMIT (3) so transient retries never drop release gating. */
#define DISPLAY_SERVICE_INPUT_MAX_CONSECUTIVE_ERRORS 4

static int32_t display_service_input_abs_i32(int32_t value)
{
    return value < 0 ? -value : value;
}

static int32_t display_service_input_pct_ceil(int32_t value, int32_t pct)
{
    return (value * pct + 99) / 100;
}

static void display_service_input_clear_gesture(display_service_input_t *input)
{
    input->gesture_tracking = false;
    input->gesture_cancelled = false;
    input->gesture_start_x = 0;
    input->gesture_start_y = 0;
}

void display_service_input_reset(display_service_input_t *input)
{
    if (input == NULL) {
        return;
    }
    memset(input, 0, sizeof(*input));
}

void display_service_input_on_exclusive_enter(display_service_input_t *input)
{
    if (input == NULL) {
        return;
    }
    /* Do not arm wait_release on enter so fast taps inside the new app are preserved. */
    display_service_input_clear_gesture(input);
}

bool display_service_input_on_exclusive_exit(display_service_input_t *input)
{
    if (input == NULL) {
        return false;
    }
    display_service_input_clear_gesture(input);
    /* Drain any active hardware touch across the focus switch back to the shared UI. */
    if (input->hw_pressed) {
        input->wait_release = true;
    }
    return input->wait_release;
}

void display_service_input_process(display_service_input_t *input,
                                   bool exit_gesture_enabled,
                                   int32_t display_width,
                                   int32_t display_height,
                                   const display_service_touch_snapshot_t *raw_snapshot,
                                   display_service_input_result_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (input == NULL) {
        return;
    }

    display_service_touch_snapshot_t snapshot = {0};
    if (raw_snapshot != NULL) {
        uint8_t count = raw_snapshot->count < DISPLAY_SERVICE_TOUCH_MAX_POINTS ? raw_snapshot->count : DISPLAY_SERVICE_TOUCH_MAX_POINTS;
        snapshot.count = count;
        for (uint8_t i = 0; i < count; i++) {
            snapshot.points[i] = raw_snapshot->points[i];
        }
    }

    input->consecutive_errors = 0;
    bool pressed = snapshot.count > 0;
    input->hw_pressed = pressed;

    if (input->wait_release) {
        if (!pressed) {
            input->wait_release = false;
            display_service_input_clear_gesture(input);
            out->suppress_touch = false;
        } else {
            out->suppress_touch = true;
        }
        return;
    }

    if (!exit_gesture_enabled || display_width <= 0 || display_height <= 0) {
        display_service_input_clear_gesture(input);
        out->snapshot = snapshot;
        out->suppress_touch = false;
        return;
    }

    int32_t edge_height = display_service_input_pct_ceil(display_height, DISPLAY_SERVICE_EXIT_GESTURE_EDGE_HEIGHT_PCT);
    int32_t min_dy = display_service_input_pct_ceil(display_height, DISPLAY_SERVICE_EXIT_GESTURE_MIN_DY_PCT);
    int32_t max_dx = display_service_input_pct_ceil(display_width, DISPLAY_SERVICE_EXIT_GESTURE_MAX_DX_PCT);
    int32_t x = pressed ? snapshot.points[0].x : 0;
    int32_t y = pressed ? snapshot.points[0].y : 0;

    if (pressed && !input->gesture_tracking) {
        input->gesture_tracking = true;
        input->gesture_cancelled = false;
        input->gesture_start_x = x;
        input->gesture_start_y = y;
    }
    if (pressed && input->gesture_tracking &&
            display_service_input_abs_i32(x - input->gesture_start_x) > max_dx) {
        input->gesture_cancelled = true;
    }
    if (pressed && input->gesture_tracking &&
            !input->gesture_cancelled &&
            input->gesture_start_y >= display_height - edge_height &&
            input->gesture_start_y - y >= min_dy) {
        /* Latch release gating at service scope so it survives session teardown and guarantees single firing. */
        input->wait_release = true;
        out->request_exit = true;
        out->suppress_touch = true;
        return;
    }

    if (!pressed) {
        display_service_input_clear_gesture(input);
    }
    out->snapshot = snapshot;
    out->suppress_touch = false;
}

void display_service_input_on_sample_error(display_service_input_t *input,
                                           display_service_input_result_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->suppress_touch = true;
    }
    if (input == NULL) {
        return;
    }
    if (input->consecutive_errors < UINT8_MAX) {
        input->consecutive_errors++;
    }
    /* Release gating after repeated bus failures so IRQ-driven touch cannot stay muted on the next tap. */
    if (input->consecutive_errors >= DISPLAY_SERVICE_INPUT_MAX_CONSECUTIVE_ERRORS) {
        display_service_input_reset(input);
    }
}
