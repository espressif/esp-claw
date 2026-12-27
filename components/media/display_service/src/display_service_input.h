/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "display_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Service-owned touch routing state shared by panel-backed and headless backends. */
typedef struct {
    bool hw_pressed;
    bool wait_release;
    bool gesture_tracking;
    bool gesture_cancelled;
    uint8_t consecutive_errors;
    int32_t gesture_start_x;
    int32_t gesture_start_y;
} display_service_input_t;

typedef struct {
    display_service_touch_snapshot_t snapshot;
    bool suppress_touch;
    bool request_exit;
} display_service_input_result_t;

void display_service_input_reset(display_service_input_t *input);

void display_service_input_on_exclusive_enter(display_service_input_t *input);

bool display_service_input_on_exclusive_exit(display_service_input_t *input);

void display_service_input_process(display_service_input_t *input,
                                   bool exit_gesture_enabled,
                                   int32_t display_width,
                                   int32_t display_height,
                                   const display_service_touch_snapshot_t *raw_snapshot,
                                   display_service_input_result_t *out);

void display_service_input_on_sample_error(display_service_input_t *input,
                                           display_service_input_result_t *out);

#ifdef __cplusplus
}
#endif
