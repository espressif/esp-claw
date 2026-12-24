/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_test_runner.h"
#include "esp_heap_caps.h"
#include "lobster_playback.h"
#include "system_ui_private.h"
#include "unity.h"

system_ui_state_t s_ui;
static bool s_home_test_active;
static system_ui_agent_activity_t s_agent;
static uint32_t s_now_ms;
static uint32_t s_random_number;
static unsigned s_activity_reads;
static bool s_framebuffer_oom;
static bool s_display_exclusive;
static bool s_snapshot_busy;
static uint16_t s_display_buffer[480 * 40];
static uint8_t s_refreshed_pixels[480][480];
static bool s_track_refresh;
static lv_point_t s_pointer_position;
static lv_indev_state_t s_pointer_state;

uint32_t __real_esp_random(void);
int64_t __real_esp_timer_get_time(void);
const char *__real_esp_err_to_name(esp_err_t err);
void *__real_heap_caps_malloc(size_t bytes, uint32_t caps);
void __real_display_service_set_default_screen_locked(lv_obj_t *screen);
bool __real_display_service_has_exclusive_session(void);

uint32_t __wrap_esp_random(void)
{
    if (!s_home_test_active) {
        return __real_esp_random();
    }
    return s_random_number;
}

int64_t __wrap_esp_timer_get_time(void)
{
    if (!s_home_test_active) {
        return __real_esp_timer_get_time();
    }
    return s_now_ms * INT64_C(1000);
}

void *__wrap_heap_caps_malloc(size_t bytes, uint32_t caps)
{
    if (!s_home_test_active) {
        return __real_heap_caps_malloc(bytes, caps);
    }
    if (caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) && bytes == LOBSTER_SURFACE_PIXELS * sizeof(uint16_t)) {
        return s_framebuffer_oom ? NULL : malloc(bytes);
    }
    return __real_heap_caps_malloc(bytes, caps);
}

const char *__wrap_esp_err_to_name(esp_err_t err)
{
    if (!s_home_test_active) {
        return __real_esp_err_to_name(err);
    }
    assert(err == ESP_ERR_NO_MEM);
    return "ESP_ERR_NO_MEM";
}

void __wrap_display_service_set_default_screen_locked(lv_obj_t *screen)
{
    if (!s_home_test_active) {
        __real_display_service_set_default_screen_locked(screen);
    }
    (void)screen;
}

bool __wrap_display_service_has_exclusive_session(void)
{
    if (!s_home_test_active) {
        return __real_display_service_has_exclusive_session();
    }
    return s_display_exclusive;
}

esp_err_t system_ui_lock(void)
{
    return ESP_OK;
}

void system_ui_unlock(void) {}

void system_ui_load_screen_locked(lv_obj_t *screen)
{
    lv_screen_load(screen);
}

void system_ui_add_click_feedback(lv_obj_t *obj)
{
    (void)obj;
}

esp_err_t system_ui_launcher_load_locked(void)
{
    s_ui.launcher_app_count = 1;
    return ESP_OK;
}

esp_err_t system_ui_launcher_create_pages_locked(void)
{
    s_ui.launcher_first_tile = lv_tileview_add_tile(s_ui.tileview, 1, 0, LV_DIR_LEFT);
    return ESP_OK;
}

void system_ui_launcher_apply_theme_locked(void) {}
void system_ui_launcher_delete_locked(void) {}

esp_err_t system_ui_post_work_event(const system_ui_work_event_t *event, TickType_t ticks)
{
    (void)event;
    (void)ticks;
    return ESP_OK;
}

static esp_err_t read_agent(system_ui_agent_activity_t *out, void *ctx)
{
    (void)ctx;
    ++s_activity_reads;
    if (s_snapshot_busy) {
        return ESP_ERR_NOT_FINISHED;
    }
    *out = s_agent;
    return ESP_OK;
}

static void advance(uint32_t elapsed_ms)
{
    s_now_ms += elapsed_ms;
    lv_tick_inc(elapsed_ms);
    lv_timer_handler();
}

static void refresh_done(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)pixels;
    if (s_track_refresh) {
        assert(area->x1 >= 0 && area->x2 < 480 && area->y1 >= 0 && area->y2 < 480);
        for (int32_t y = area->y1; y <= area->y2; ++y) {
            memset(&s_refreshed_pixels[y][area->x1], 1, lv_area_get_width(area));
        }
    }
    lv_display_flush_ready(display);
}

static void read_pointer(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = s_pointer_position;
    data->state = s_pointer_state;
}

static void send_pointer(lv_indev_t *indev, int32_t x, int32_t y, lv_indev_state_t state)
{
    s_pointer_position = (lv_point_t) {
        .x = x, .y = y
    };
    s_pointer_state = state;
    lv_indev_read(indev);
    advance(20);
}

static void tap_and_check_refresh(lv_indev_t *indev, lv_obj_t *content, int32_t y)
{
    send_pointer(indev, 240, y, LV_INDEV_STATE_PRESSED);
    memset(s_refreshed_pixels, 0, sizeof(s_refreshed_pixels));
    s_track_refresh = true;
    send_pointer(indev, 240, y, LV_INDEV_STATE_RELEASED);
    advance(50);
    s_track_refresh = false;

    lv_area_t area;
    lv_obj_get_coords(content, &area);
    for (int32_t row = area.y1; row <= area.y2; ++row) {
        for (int32_t col = area.x1; col <= area.x2; ++col) {
            TEST_ASSERT_TRUE(s_refreshed_pixels[row][col]);
        }
    }
}

static void test_network_view(lv_display_t *display)
{
    lv_obj_t *image = lv_obj_get_child(s_ui.home_tile, 0);
    lv_obj_t *caption = lv_obj_get_child(s_ui.home_tile, 1);
    lv_obj_t *content = lv_obj_get_child(s_ui.home_tile, 2);
    s_ui.network = (system_ui_network_snapshot_t) {
        .sta_connected = true, .sta_ssid = "Office", .sta_ip = "192.168.1.42",
    };

    lv_indev_t *indev = lv_indev_create();
    TEST_ASSERT_NOT_NULL(indev);
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(indev, display);
    lv_indev_set_read_cb(indev, read_pointer);
    lv_indev_set_mode(indev, LV_INDEV_MODE_EVENT);

    tap_and_check_refresh(indev, content, 240);
    TEST_ASSERT_TRUE(lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_TRUE(lv_obj_has_flag(caption, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_UINT(3, lv_obj_get_child_count(content));
    TEST_ASSERT_FALSE(lv_obj_has_flag(lv_obj_get_child(content, 0), LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_STRING("Wi-Fi: Office", lv_label_get_text(lv_obj_get_child(content, 1)));
    lv_obj_t *address = lv_obj_get_child(content, 2);
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.42/\nJoin the same Wi-Fi first", lv_label_get_text(address));

    lv_area_t address_area;
    lv_obj_get_coords(address, &address_area);
    int32_t y = (address_area.y1 + address_area.y2) / 2;
    for (int32_t x = 416; x >= 64; x -= 32) {
        send_pointer(indev, x, y, LV_INDEV_STATE_PRESSED);
    }
    send_pointer(indev, 64, y, LV_INDEV_STATE_RELEASED);
    for (int i = 0; i < 30; ++i) {
        advance(20);
    }
    TEST_ASSERT_EQUAL_PTR(s_ui.launcher_first_tile, lv_tileview_get_tile_active(s_ui.tileview));

    lv_tileview_set_tile(s_ui.tileview, s_ui.home_tile, LV_ANIM_OFF);
    advance(50);
    TEST_ASSERT_EQUAL_UINT(3, lv_obj_get_child_count(content));
    tap_and_check_refresh(indev, content, y);
    TEST_ASSERT_FALSE(lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_FALSE(lv_obj_has_flag(caption, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_UINT(0, lv_obj_get_child_count(content));
    lv_indev_delete(indev);
}

static void finish(system_ui_agent_result_t result)
{
    s_agent.phase = SYSTEM_UI_AGENT_IDLE;
    s_agent.last_result = result;
    s_agent.completed_at_us = __wrap_esp_timer_get_time();
    s_agent.active_subagents = 0;
    ++s_agent.completion_seq;
}

static void check_composition(void)
{
    lv_draw_buf_t *snapshot = lv_snapshot_take(s_ui.home_screen, LV_COLOR_FORMAT_RGB565);
    TEST_ASSERT_NOT_NULL(snapshot);
    TEST_ASSERT_EQUAL(480, snapshot->header.w);
    TEST_ASSERT_EQUAL(480, snapshot->header.h);
    unsigned red_pixels = 0;
    for (unsigned y = 0; y < snapshot->header.h; ++y) {
        const uint16_t *row = (const uint16_t *)(snapshot->data + y * snapshot->header.stride);
        for (unsigned x = 0; x < snapshot->header.w; ++x) {
            unsigned red = ((row[x] >> 11) & 31) * 255 / 31;
            unsigned green = ((row[x] >> 5) & 63) * 255 / 63;
            unsigned blue = (row[x] & 31) * 255 / 31;
            if (red > 140 && red > green * 2 && red > blue * 2) {
                TEST_ASSERT_TRUE(x >= 80 && x < 400 && y >= 104 && y < 408);
                ++red_pixels;
            }
        }
    }
    TEST_ASSERT_GREATER_THAN(15000U, red_pixels);
    lv_draw_buf_destroy(snapshot);
}

static void test_home_layout(int32_t width, int32_t height, bool animated)
{
    lv_display_t *display = lv_display_create(width, height);
    TEST_ASSERT_NOT_NULL(display);
    lv_display_set_default(display);
    lv_display_set_buffers(display, s_display_buffer, NULL, sizeof(s_display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, refresh_done);
    s_ui = (system_ui_state_t) {
        .width = width, .height = height, .started = true, .get_agent_activity = read_agent
    };
    s_agent = (system_ui_agent_activity_t) {
        .phase = SYSTEM_UI_AGENT_IDLE
    };
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_create_home_locked());
    TEST_ASSERT_EQUAL(animated, s_ui.home_lobster != NULL);
    advance(50);

    if (animated) {
        lv_obj_t *caption = lv_obj_get_child(s_ui.home_tile, 1);
        TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
        lv_area_t status_area;
        lv_area_t time_area;
        lv_area_t caption_area;
        lv_obj_get_coords(lv_obj_get_parent(s_ui.status_label), &status_area);
        lv_obj_get_coords(s_ui.time_label, &time_area);
        lv_obj_get_coords(caption, &caption_area);
        TEST_ASSERT_TRUE(caption_area.y2 < height && caption_area.x1 >= 0 && caption_area.x2 < width);
        TEST_ASSERT_TRUE(status_area.x2 < time_area.x1 || status_area.y2 < time_area.y1);
        int32_t header_bottom = system_ui_max_i32(status_area.y2, time_area.y2);

        lv_draw_buf_t *snapshot = lv_snapshot_take(s_ui.home_screen, LV_COLOR_FORMAT_RGB565);
        TEST_ASSERT_NOT_NULL(snapshot);
        TEST_ASSERT_EQUAL(width, (int32_t)snapshot->header.w);
        TEST_ASSERT_EQUAL(height, (int32_t)snapshot->header.h);
        unsigned red_pixels = 0;
        for (int32_t y = 0; y < height; ++y) {
            const uint16_t *row = (const uint16_t *)(snapshot->data + y * snapshot->header.stride);
            for (int32_t x = 0; x < width; ++x) {
                uint16_t pixel = row[x];
                if ((pixel >> 11) > 18 && ((pixel >> 5) & 63) < 25 && (pixel & 31) < 13) {
                    TEST_ASSERT_TRUE(y > header_bottom && y < caption_area.y1 && x > 0 && x < width - 1);
                    ++red_pixels;
                }
            }
        }
        TEST_ASSERT_GREATER_THAN(2500U, red_pixels);
        lv_draw_buf_destroy(snapshot);
    }
    system_ui_delete_home_locked();
    lv_display_delete(display);
}

void claw_test_case_setup(void)
{
    memset(&s_ui, 0, sizeof(s_ui));
    memset(&s_agent, 0, sizeof(s_agent));
    s_now_ms = 0;
    s_random_number = 0;
    s_activity_reads = 0;
    s_framebuffer_oom = false;
    s_display_exclusive = false;
    s_snapshot_busy = false;
    s_track_refresh = false;
    s_home_test_active = true;
}

void claw_test_case_teardown(void)
{
    s_framebuffer_oom = false;
    s_display_exclusive = false;
    s_home_test_active = false;
}

TEST_CASE("lobster playback and character render bounds stay in surface", "[system_ui]")
{
    lobster_playback_t playback = {0};
    system_ui_agent_activity_t activity = {.phase = SYSTEM_UI_AGENT_IDLE};
    s_random_number = 25;
    lobster_playback_update(&playback, &activity, 0, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_IDLE, playback.pose);
    TEST_ASSERT_EQUAL_INT64(45000000, playback.hello_at_us);
    lobster_playback_update(&playback, &activity, 44999999, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_IDLE, playback.pose);
    lobster_playback_update(&playback, &activity, 45000000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_HELLO, playback.pose);
    s_random_number = 0;
    lobster_playback_update(&playback, &activity, 46900000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_IDLE, playback.pose);
    TEST_ASSERT_EQUAL_INT64(66900000, playback.hello_at_us);
    lobster_playback_update(&playback, &activity, 66900000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_HELLO, playback.pose);
    activity.phase = SYSTEM_UI_AGENT_WORKING;
    lobster_playback_update(&playback, &activity, 66950000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_WORK, playback.pose);
    TEST_ASSERT_EQUAL_INT64(0, playback.hello_at_us);

    activity.phase = SYSTEM_UI_AGENT_IDLE;
    activity.last_result = SYSTEM_UI_AGENT_RESULT_SUCCEEDED;
    activity.completed_at_us = 67100000;
    activity.completion_seq = 1;
    lobster_playback_update(&playback, &activity, 67100000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_HAPPY, playback.pose);
    lobster_playback_update(&playback, &activity, 68100000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_HAPPY, playback.pose);
    TEST_ASSERT_EQUAL_INT64(67100000, playback.started_at_us);
    activity.phase = SYSTEM_UI_AGENT_WORKING;
    activity.last_result = SYSTEM_UI_AGENT_RESULT_NONE;
    lobster_playback_update(&playback, &activity, 68150000, __wrap_esp_random);
    TEST_ASSERT_EQUAL(LOBSTER_WORK, playback.pose);
    TEST_ASSERT_EQUAL_INT64(0, playback.effect_until_us);

    lobster_scene_t *scene = lobster_scene_create();
    uint16_t *pixels = malloc(LOBSTER_SURFACE_PIXELS * sizeof(*pixels));
    TEST_ASSERT_NOT_NULL(scene);
    TEST_ASSERT_NOT_NULL(pixels);
    TEST_ASSERT_FALSE(lobster_scene_render(scene, pixels, LOBSTER_SURFACE_PIXELS - 1, LOBSTER_IDLE, 0));
    for (unsigned pose = 0; pose < LOBSTER_POSE_COUNT; ++pose) {
        for (unsigned frame = 0; frame < 200; ++frame) {
            TEST_ASSERT_TRUE(lobster_scene_render(scene, pixels, LOBSTER_SURFACE_PIXELS, pose, frame / 20.0f));
            for (unsigned x = 0; x < LOBSTER_SURFACE_WIDTH; ++x) {
                TEST_ASSERT_EQUAL_UINT16(0, pixels[x]);
                TEST_ASSERT_EQUAL_UINT16(0, pixels[LOBSTER_SURFACE_PIXELS - LOBSTER_SURFACE_WIDTH + x]);
            }
            for (unsigned y = 0; y < LOBSTER_SURFACE_HEIGHT; ++y) {
                TEST_ASSERT_EQUAL_UINT16(0, pixels[y * LOBSTER_SURFACE_WIDTH]);
                TEST_ASSERT_EQUAL_UINT16(0, pixels[(y + 1) * LOBSTER_SURFACE_WIDTH - 1]);
            }
        }
    }
    lobster_scene_destroy(scene);
    free(pixels);
    pixels = NULL;
}

TEST_CASE("home layouts, composed poses, QR toggle, launcher swipe, display ownership and clock fallback", "[system_ui]")
{
    lv_init();
    lv_display_t *display = lv_display_create(480, 480);
    TEST_ASSERT_NOT_NULL(display);
    lv_display_set_buffers(display, s_display_buffer, NULL, sizeof(s_display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, refresh_done);
    s_ui = (system_ui_state_t) {
        .width = 480, .height = 480, .started = true, .get_agent_activity = read_agent
    };
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_create_home_locked());
    TEST_ASSERT_NOT_NULL(s_ui.home_lobster);
    lv_obj_t *caption = lv_obj_get_child(s_ui.home_tile, 1);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent not ready", lv_label_get_text(caption));
    s_agent.phase = SYSTEM_UI_AGENT_IDLE;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
    check_composition();
    advance(20000);
    advance(650);
    check_composition();

    s_agent.phase = SYSTEM_UI_AGENT_WORKING;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent working", lv_label_get_text(caption));
    s_agent.active_subagents = 1;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Working (1 subagent)", lv_label_get_text(caption));
    s_agent.active_subagents = 2;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Working (2 subagents)", lv_label_get_text(caption));
    s_agent.active_subagents = 0;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent working", lv_label_get_text(caption));
    advance(200);
    check_composition();
    s_snapshot_busy = true;
    s_agent.phase = SYSTEM_UI_AGENT_WAITING;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent working", lv_label_get_text(caption));
    s_snapshot_busy = false;
    s_agent.active_subagents = 1;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Approval needed", lv_label_get_text(caption));
    s_agent.active_subagents = 0;
    s_agent.phase = SYSTEM_UI_AGENT_WORKING;
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent working", lv_label_get_text(caption));
    finish(SYSTEM_UI_AGENT_RESULT_SUCCEEDED);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent finished", lv_label_get_text(caption));
    advance(650);
    check_composition();
    advance(1100);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
    finish(SYSTEM_UI_AGENT_RESULT_FAILED);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent failed", lv_label_get_text(caption));
    finish(SYSTEM_UI_AGENT_RESULT_CANCELLED);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent cancelled", lv_label_get_text(caption));

    lv_tileview_set_tile(s_ui.tileview, s_ui.launcher_first_tile, LV_ANIM_OFF);
    unsigned reads = s_activity_reads;
    finish(SYSTEM_UI_AGENT_RESULT_SUCCEEDED);
    advance(50);
    TEST_ASSERT_EQUAL_UINT(reads, s_activity_reads);
    lv_tileview_set_tile(s_ui.tileview, s_ui.home_tile, LV_ANIM_OFF);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
    s_display_exclusive = true;
    system_ui_home_sync_visibility_locked();
    reads = s_activity_reads;
    advance(50);
    TEST_ASSERT_EQUAL_UINT(reads, s_activity_reads);
    s_display_exclusive = false;
    system_ui_home_sync_visibility_locked();
    advance(50);
    TEST_ASSERT_GREATER_THAN(reads, s_activity_reads);

    s_framebuffer_oom = true;
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_reload_home());
    TEST_ASSERT_NULL(s_ui.home_lobster);
    TEST_ASSERT_GREATER_THAN(100, lv_obj_get_height(s_ui.time_label));
    s_framebuffer_oom = false;
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_reload_home());
    TEST_ASSERT_NOT_NULL(s_ui.home_lobster);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(lv_obj_get_child(s_ui.home_tile, 1)));
    test_network_view(display);
    s_ui.network = (system_ui_network_snapshot_t) {
        .ap_credentials_available = true, .ap_ssid = "ESP-Claw", .ap_ip = "192.168.4.1", .ap_password = "secret",
    };
    system_ui_home_network_open_locked();
    TEST_ASSERT_TRUE(system_ui_home_network_is_open_locked());
    TEST_ASSERT_EQUAL_STRING("Hotspot: ESP-Claw", lv_label_get_text(lv_obj_get_child(s_ui.home_network.content, 1)));
    TEST_ASSERT_EQUAL_STRING("Open http://192.168.4.1\nSet Wi-Fi in Basic Settings",
                             lv_label_get_text(lv_obj_get_child(s_ui.home_network.content, 2)));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_reload_home());
    TEST_ASSERT_TRUE(system_ui_home_network_is_open_locked());
    /* Without a loaded CJK font, Chinese falls back to English. */
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_set_language(SYSTEM_UI_LANGUAGE_ZH_CN));
    TEST_ASSERT_EQUAL_STRING("Hotspot: ESP-Claw", lv_label_get_text(lv_obj_get_child(s_ui.home_network.content, 1)));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_set_language(SYSTEM_UI_LANGUAGE_EN));
    system_ui_delete_home_locked();
    lv_display_delete(display);

    test_home_layout(320, 240, true);
    test_home_layout(240, 240, true);
    test_home_layout(284, 240, true);
    test_home_layout(240, 284, true);
    test_home_layout(360, 360, true);
    test_home_layout(800, 480, true);
    test_home_layout(1024, 600, true);
    test_home_layout(135, 240, false);
    lv_deinit();
}
