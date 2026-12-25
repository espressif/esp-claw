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
void __real_display_service_port_get_info(display_service_info_t *info);
uint8_t __real_display_service_port_read_touch(display_service_touch_point_t *points, uint8_t max_points);

static esp_err_t s_raw_result = ESP_OK;
static int s_last_blit_width;
static uint8_t *s_panel_frames[DISPLAY_TEST_PANEL_MAX_FRAMES];
static unsigned s_panel_count;
static unsigned s_panel_next;
static bool s_touch_enabled;
static bool s_touch_pressed;
static int32_t s_touch_x;
static int32_t s_touch_y;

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

void display_test_touch_enable(bool enable)
{
    s_touch_enabled = enable;
    if (!enable) {
        s_touch_pressed = false;
        s_touch_x = 0;
        s_touch_y = 0;
    }
}

void display_test_touch_set(int32_t x, int32_t y, bool pressed)
{
    s_touch_x = x;
    s_touch_y = y;
    s_touch_pressed = pressed;
}

void display_test_raw_reset(void)
{
    s_raw_result = ESP_OK;
    s_last_blit_width = 0;
    s_panel_count = 0;
    s_panel_next = 0;
    s_touch_enabled = false;
    s_touch_pressed = false;
    s_touch_x = 0;
    s_touch_y = 0;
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
        .pixels = s_raw_result == ESP_OK ? s_panel_frames[s_panel_next] : NULL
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

void __wrap_display_service_port_get_info(display_service_info_t *info)
{
    __real_display_service_port_get_info(info);
    if (s_touch_enabled && info != NULL) {
        info->touch_available = true;
    }
}

uint8_t __wrap_display_service_port_read_touch(display_service_touch_point_t *points, uint8_t max_points)
{
    if (!s_touch_enabled) {
        return __real_display_service_port_read_touch(points, max_points);
    }
    if (!s_touch_pressed || points == NULL || max_points == 0) {
        return 0;
    }
    points[0] = (display_service_touch_point_t) {
        .id = 0,
        .x = s_touch_x,
        .y = s_touch_y,
    };
    return 1;
}
