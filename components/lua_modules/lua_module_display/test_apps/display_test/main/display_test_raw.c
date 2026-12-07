/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_test_raw.h"

#include <stddef.h>

esp_err_t __real_display_service_session_raw_blit(display_service_session_handle_t session,
                                                  const display_service_raw_blit_t *blit);
esp_err_t __real_display_service_session_raw_frame_acquire(display_service_session_handle_t session,
                                                           display_service_raw_frame_t *frame);
esp_err_t __real_display_service_session_raw_frame_submit(display_service_session_handle_t session, void *frame_buffer);

static esp_err_t s_raw_result = ESP_OK;
static int s_last_blit_width;
static uint8_t *s_panel_frames[DISPLAY_TEST_PANEL_MAX_FRAMES];
static unsigned s_panel_count;
static unsigned s_panel_next;
static uint32_t s_panel_generation;

void display_test_raw_fail_with(esp_err_t result)
{
    s_raw_result = result;
}

int display_test_raw_last_blit_width(void)
{
    return s_last_blit_width;
}

void display_test_raw_lend_frames(uint8_t *const frames[], unsigned count)
{
    s_panel_count = count <= DISPLAY_TEST_PANEL_MAX_FRAMES ? count : DISPLAY_TEST_PANEL_MAX_FRAMES;
    s_panel_next = 0;
    for (unsigned i = 0; i < s_panel_count; ++i) {
        s_panel_frames[i] = frames[i];
    }
}

void display_test_raw_suspend(void)
{
    s_panel_generation++;
}

void display_test_raw_reset(void)
{
    s_raw_result = ESP_OK;
    s_last_blit_width = 0;
    s_panel_count = 0;
    s_panel_next = 0;
    s_panel_generation = 0;
}

esp_err_t __wrap_display_service_session_raw_blit(display_service_session_handle_t session,
                                                  const display_service_raw_blit_t *blit)
{
    if (s_raw_result != ESP_OK) {
        return s_raw_result;
    }
    esp_err_t err = __real_display_service_session_raw_blit(session, blit);
    if (err == ESP_OK) {
        s_last_blit_width = blit->x_end - blit->x_start;
    }
    return err;
}

esp_err_t __wrap_display_service_session_raw_frame_acquire(display_service_session_handle_t session,
                                                           display_service_raw_frame_t *frame)
{
    if (s_panel_count == 0) {
        return __real_display_service_session_raw_frame_acquire(session, frame);
    }
    *frame = (display_service_raw_frame_t) {
        .pixels = s_raw_result == ESP_OK ? s_panel_frames[s_panel_next] : NULL, .generation = s_panel_generation
    };
    return s_raw_result;
}

esp_err_t __wrap_display_service_session_raw_frame_submit(display_service_session_handle_t session, void *frame_buffer)
{
    if (s_panel_count == 0) {
        return __real_display_service_session_raw_frame_submit(session, frame_buffer);
    }
    if (s_raw_result != ESP_OK) {
        return s_raw_result;
    }
    if (frame_buffer != s_panel_frames[s_panel_next]) {
        return ESP_ERR_INVALID_ARG;
    }
    s_panel_next = (s_panel_next + 1) % s_panel_count;
    return ESP_OK;
}
