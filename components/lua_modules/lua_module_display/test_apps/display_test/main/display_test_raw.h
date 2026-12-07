/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#include "display_service.h"

/* Wrapped display_service RAW calls: fault injection and fake switchable panel framebuffers. */

#define DISPLAY_TEST_PANEL_MAX_FRAMES 3

/** Make every RAW call return result until reset; ESP_OK forwards blits to the headless service. */
void display_test_raw_fail_with(esp_err_t result);

/** Width of the last blit that reached the headless service. */
int display_test_raw_last_blit_width(void);

/** Lend frames in rotation through raw_frame_acquire(); count 0 forwards to the headless service. */
void display_test_raw_lend_frames(uint8_t *const frames[], unsigned count);

/** Act as a RAW suspend: lent frames keep their buffers but move to a new generation. */
void display_test_raw_suspend(void);

void display_test_raw_reset(void);
