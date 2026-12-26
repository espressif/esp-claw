/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "app_registry.h"
#include "claw_paths.h"
#include "claw_test_runner.h"
#include "esp_heap_caps.h"
#include "home_screen.h"
#include "launcher.h"
#include "launcher_icon.h"
#include "lobster_playback.h"
#include "png.h"
#include "system_ui_private.h"
#include "system_ui_settings.h"
#include "unity.h"

static system_ui_home_t s_home;
static system_ui_fonts_t s_fonts;
static bool s_home_test_active;
static bool s_scene_supported_mock = true;
static system_ui_agent_activity_t s_agent;
static uint32_t s_now_ms;
static uint32_t s_random_number;
static unsigned s_activity_reads;
static unsigned s_next_theme_calls;
static unsigned s_launcher_tap_calls;
static unsigned s_launcher_remove_calls;
static char s_last_removed_id[SYSTEM_UI_LAUNCHER_ID_LEN];
static bool s_framebuffer_oom;
static bool s_display_exclusive;
static bool s_snapshot_busy;
static uint16_t s_display_buffer[480 * 40];
static uint8_t s_refreshed_pixels[480][480];
static bool s_track_refresh;
static lv_point_t s_pointer_position;
static lv_indev_state_t s_pointer_state;
static size_t s_mock_app_count = 1;

uint32_t __real_esp_random(void);
int64_t __real_esp_timer_get_time(void);
const char *__real_esp_err_to_name(esp_err_t err);
void *__real_heap_caps_malloc(size_t bytes, uint32_t caps);
void __real_display_service_set_default_screen_locked(lv_obj_t *screen);
bool __real_display_service_has_exclusive_session(void);
esp_err_t __real_app_registry_foreach(app_registry_entry_cb_t cb, void *user_ctx);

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
    return err == ESP_ERR_NO_MEM ? "ESP_ERR_NO_MEM" : __real_esp_err_to_name(err);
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

esp_err_t __wrap_app_registry_foreach(app_registry_entry_cb_t cb, void *user_ctx)
{
    if (!s_home_test_active) {
        return __real_app_registry_foreach(cb, user_ctx);
    }
    static const app_registry_entry_t entries[] = {
        {.app_id = "app_01", .display_name = "One", .entry = "/apps/01/main.lua", .order = 1, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_READONLY, .background = false},
        {.app_id = "app_02", .display_name = "Two", .entry = "/apps/02/main.lua", .order = 2, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = true},
        {.app_id = "app_03", .display_name = "Three", .entry = "/apps/03/main.lua", .order = 3, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_04", .display_name = "Four", .entry = "/apps/04/main.lua", .order = 4, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_05", .display_name = "Five", .entry = "/apps/05/main.lua", .order = 5, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_06", .display_name = "Six", .entry = "/apps/06/main.lua", .order = 6, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_07", .display_name = "Seven", .entry = "/apps/07/main.lua", .order = 7, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_08", .display_name = "Eight", .entry = "/apps/08/main.lua", .order = 8, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_09", .display_name = "Nine", .entry = "/apps/09/main.lua", .order = 9, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_10", .display_name = "Ten", .entry = "/apps/10/main.lua", .order = 10, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
        {.app_id = "app_11", .display_name = "Eleven", .entry = "/apps/11/main.lua", .order = 11, .visible = true, .manage_mode = APP_REGISTRY_MANAGE_MODE_RUNTIME, .background = false},
    };
    size_t max_count = sizeof(entries) / sizeof(entries[0]);
    size_t limit = s_mock_app_count < max_count ? s_mock_app_count : max_count;
    for (size_t i = 0; i < limit; ++i) {
        esp_err_t err = cb(&entries[i], user_ctx);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

/* Stubs for runtime hooks; JPEG decoding uses the real Linux stub in launcher_icon.c. */
bool system_ui_runtime_scene_supported(void)
{
    return s_scene_supported_mock;
}

esp_err_t system_ui_runtime_list_theme_capability(bool *out_scene_supported)
{
    if (!out_scene_supported) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_scene_supported = s_scene_supported_mock;
    return ESP_OK;
}

esp_err_t system_ui_runtime_snapshot_for_settings(system_ui_settings_snapshot_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    out->scene_supported = s_scene_supported_mock;
    out->generation = 1;
    out->theme_error = system_ui_home_theme_error(&s_home);
    strlcpy(out->current_theme_id, system_ui_home_theme_info(&s_home.theme)->id, sizeof(out->current_theme_id));
    return ESP_OK;
}

static char s_configured_theme_id[SYSTEM_UI_THEME_ID_CAPACITY];
static int s_apply_calls;

esp_err_t system_ui_runtime_apply_settings(uint32_t generation, system_ui_theme_change_handle_t theme,
                                           const char *target_theme_id, system_ui_language_t language)
{
    (void)generation;
    (void)theme;
    strlcpy(s_configured_theme_id, target_theme_id ? target_theme_id : "", sizeof(s_configured_theme_id));
    s_apply_calls++;
    system_ui_home_apply_language_locked(&s_home, language);
    return ESP_OK;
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

void system_ui_click_feedback(void)
{
}

esp_err_t system_ui_prepare_home_theme(const char *theme_id, system_ui_theme_change_handle_t *out)
{
    (void)theme_id;
    (void)out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t system_ui_finish_home_theme(system_ui_theme_change_handle_t change, bool apply)
{
    (void)change;
    (void)apply;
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

static void on_next_theme(void *ctx)
{
    (void)ctx;
    ++s_next_theme_calls;
}

static void on_launcher_tap(const system_ui_launcher_app_t *app, void *ctx)
{
    (void)app;
    (void)ctx;
    ++s_launcher_tap_calls;
}

static void on_launcher_remove(const system_ui_launcher_app_t *app, void *ctx)
{
    (void)ctx;
    ++s_launcher_remove_calls;
    strlcpy(s_last_removed_id, app ? app->id : "", sizeof(s_last_removed_id));
}

static void init_home_fixture(uint32_t width, uint32_t height, bool active)
{
    s_home = (system_ui_home_t) {
        .width = width,
        .height = height,
        .active = active,
        .hooks = {
            .fonts = &s_fonts,
            .on_next_theme = on_next_theme,
            .on_launcher_tap = on_launcher_tap,
            .on_launcher_remove = on_launcher_remove,
            .get_agent_activity = read_agent,
        },
    };
    system_ui_home_theme_init_classic(&s_home.theme);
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

static void sample_pointer(lv_indev_t *indev, int32_t x, int32_t y, lv_indev_state_t state)
{
    s_pointer_position = (lv_point_t) {
        .x = x, .y = y
    };
    s_pointer_state = state;
    lv_indev_read(indev);
}

static void send_pointer(lv_indev_t *indev, int32_t x, int32_t y, lv_indev_state_t state)
{
    sample_pointer(indev, x, y, state);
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
    lv_obj_t *image = lv_obj_get_child(s_home.home_tile, 0);
    lv_obj_t *caption = s_home.scene_view.caption;
    lv_obj_t *content = s_home.content_host;
    system_ui_network_snapshot_t net = {
        .sta_connected = true, .sta_ssid = "Office", .sta_ip = "192.168.1.42",
    };
    system_ui_home_set_network_locked(&s_home, &net);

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
    // Test the same drag on a fast display and on a bandwidth-limited panel.
    const uint32_t intervals[] = {20, 64};
    const int32_t step = 32;
    for (size_t i = 0; i < sizeof(intervals) / sizeof(intervals[0]); ++i) {
        for (int32_t x = 416; x >= 64; x -= step) {
            sample_pointer(indev, x, y, LV_INDEV_STATE_PRESSED);
            advance(intervals[i]);
        }
        int32_t last = lv_obj_get_scroll_x(s_home.tileview);
        sample_pointer(indev, 64, y, LV_INDEV_STATE_RELEASED);
        int32_t first_step = lv_obj_get_scroll_x(s_home.tileview) - last;
        TEST_ASSERT_INT32_WITHIN(step / 3, step, first_step);
        for (uint32_t ms = 0; ms < 600; ms += intervals[i]) {
            advance(intervals[i]);
            int32_t x = lv_obj_get_scroll_x(s_home.tileview);
            TEST_ASSERT_GREATER_OR_EQUAL_INT32(last, x);
            TEST_ASSERT_LESS_OR_EQUAL_INT32((int32_t)s_home.width, x);
            last = x;
        }
        TEST_ASSERT_EQUAL_INT32(s_home.width, last);
        TEST_ASSERT_EQUAL_PTR(system_ui_launcher_first_tile(&s_home.launcher), lv_tileview_get_tile_active(s_home.tileview));
        lv_tileview_set_tile(s_home.tileview, s_home.home_tile, LV_ANIM_OFF);
        advance(50);
    }
    TEST_ASSERT_EQUAL_UINT(3, lv_obj_get_child_count(content));
    tap_and_check_refresh(indev, content, y);
    TEST_ASSERT_FALSE(lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_FALSE(lv_obj_has_flag(caption, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_UINT(0, lv_obj_get_child_count(content));

    // Long press on the home content host triggers theme cycling without relying on network view.
    s_next_theme_calls = 0;
    send_pointer(indev, 240, 240, LV_INDEV_STATE_PRESSED);
    advance(600);
    send_pointer(indev, 240, 240, LV_INDEV_STATE_RELEASED);
    advance(50);
    TEST_ASSERT_EQUAL_UINT(1, s_next_theme_calls);
    TEST_ASSERT_FALSE(system_ui_home_is_network_card_open(&s_home));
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
    lv_draw_buf_t *snapshot = lv_snapshot_take(s_home.screen, LV_COLOR_FORMAT_RGB565);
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
    init_home_fixture((uint32_t)width, (uint32_t)height, true);
    s_agent = (system_ui_agent_activity_t) {
        .phase = SYSTEM_UI_AGENT_IDLE
    };
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_create_locked(&s_home));
    TEST_ASSERT_EQUAL(animated, system_ui_scene_view_has_character(&s_home.scene_view));
    advance(50);

    if (animated) {
        lv_obj_t *caption = s_home.scene_view.caption;
        TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
        lv_area_t status_area;
        lv_area_t time_area;
        lv_area_t caption_area;
        lv_obj_get_coords(lv_obj_get_parent(s_home.status_label), &status_area);
        lv_obj_get_coords(s_home.time_label, &time_area);
        lv_obj_get_coords(caption, &caption_area);
        TEST_ASSERT_TRUE(caption_area.y2 < height && caption_area.x1 >= 0 && caption_area.x2 < width);
        TEST_ASSERT_TRUE(status_area.x2 < time_area.x1 || status_area.y2 < time_area.y1);
        int32_t header_bottom = system_ui_max_i32(status_area.y2, time_area.y2);

        lv_draw_buf_t *snapshot = lv_snapshot_take(s_home.screen, LV_COLOR_FORMAT_RGB565);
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
    system_ui_home_delete_locked(&s_home);
    system_ui_home_theme_release(&s_home.theme);
    lv_display_delete(display);
}

void claw_test_case_setup(void)
{
    memset(&s_home, 0, sizeof(s_home));
    memset(&s_fonts, 0, sizeof(s_fonts));
    memset(&s_agent, 0, sizeof(s_agent));
    s_now_ms = 0;
    s_random_number = 0;
    s_activity_reads = 0;
    s_next_theme_calls = 0;
    s_launcher_tap_calls = 0;
    s_launcher_remove_calls = 0;
    s_last_removed_id[0] = '\0';
    s_mock_app_count = 1;
    s_scene_supported_mock = true;
    s_framebuffer_oom = false;
    s_display_exclusive = false;
    s_snapshot_busy = false;
    s_track_refresh = false;
    s_pointer_position = (lv_point_t) {
        0, 0
    };
    s_pointer_state = LV_INDEV_STATE_RELEASED;
    s_home_test_active = true;
}

void claw_test_case_teardown(void)
{
    if (lv_is_initialized()) {
        system_ui_home_delete_locked(&s_home);
        system_ui_home_theme_release(&s_home.theme);
        lv_deinit();
    } else {
        system_ui_home_release_detached(&s_home);
    }
    s_framebuffer_oom = false;
    s_display_exclusive = false;
    s_home_test_active = false;
}

TEST_CASE("default theme resolution and settings validation enforce clock-only boundaries", "[system_ui]")
{
    const char *resolved = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_resolve_theme_id("", true, &resolved));
    TEST_ASSERT_EQUAL_STRING(system_ui_default_theme_id(), resolved);
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_resolve_theme_id(NULL, true, &resolved));
    TEST_ASSERT_EQUAL_STRING(system_ui_default_theme_id(), resolved);
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_resolve_theme_id("", false, &resolved));
    TEST_ASSERT_EQUAL_STRING(SYSTEM_UI_THEME_ID_CLOCK, resolved);
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_resolve_theme_id(SYSTEM_UI_THEME_ID_CLOCK, false, &resolved));
    TEST_ASSERT_EQUAL_STRING(SYSTEM_UI_THEME_ID_CLOCK, resolved);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, system_ui_resolve_theme_id(SYSTEM_UI_THEME_ID_CLASSIC, false, &resolved));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, system_ui_resolve_theme_id("reef", false, &resolved));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, system_ui_resolve_theme_id("Invalid ID", true, &resolved));

    const char *message = NULL;
    s_scene_supported_mock = false;
    system_ui_settings_t settings = {.theme_id = "", .ui_language = "zh-cn"};
    TEST_ASSERT_EQUAL(ESP_OK, settings_schema_validate(&system_ui_settings_schema, &settings, &message));
    strlcpy(settings.theme_id, SYSTEM_UI_THEME_ID_CLASSIC, sizeof(settings.theme_id));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, settings_schema_validate(&system_ui_settings_schema, &settings, &message));
    if (strcmp(system_ui_default_theme_id(), SYSTEM_UI_THEME_ID_CLOCK) != 0) {
        strlcpy(settings.theme_id, system_ui_default_theme_id(), sizeof(settings.theme_id));
        TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, settings_schema_validate(&system_ui_settings_schema, &settings, &message));
    }

    s_scene_supported_mock = true;
    strlcpy(settings.theme_id, "reef", sizeof(settings.theme_id));
    TEST_ASSERT_EQUAL(ESP_OK, settings_schema_validate(&system_ui_settings_schema, &settings, &message));
    strlcpy(settings.theme_id, "Bad!", sizeof(settings.theme_id));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, settings_schema_validate(&system_ui_settings_schema, &settings, &message));

    // Verify theme change skips decode during an exclusive display session and records the target for on-resume sync.
    init_home_fixture(320, 240, true);
    s_home_test_active = true;
    s_display_exclusive = true;
    s_apply_calls = 0;
    s_configured_theme_id[0] = '\0';
    system_ui_settings_t cfg = {.theme_id = SYSTEM_UI_THEME_ID_CLOCK, .ui_language = "zh-cn"};
    system_ui_settings_change_handle_t change = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_prepare_settings(&cfg, &change));
    TEST_ASSERT_NOT_NULL(change);
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_finish_settings(change, true));
    TEST_ASSERT_EQUAL_INT(1, s_apply_calls);
    TEST_ASSERT_EQUAL_STRING(SYSTEM_UI_THEME_ID_CLOCK, s_configured_theme_id);
    TEST_ASSERT_EQUAL(SYSTEM_UI_LANGUAGE_ZH_CN, s_home.language);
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
    uint8_t *alpha = calloc(LOBSTER_SURFACE_PIXELS, 1);
    uint8_t *attachment = calloc(LOBSTER_ATTACHMENT_WIDTH * LOBSTER_ATTACHMENT_HEIGHT * LOBSTER_ATTACHMENT_CHANNELS, 1);
    uint16_t *with_antennae = malloc(LOBSTER_SURFACE_PIXELS * sizeof(*with_antennae));
    TEST_ASSERT_NOT_NULL(alpha);
    TEST_ASSERT_NOT_NULL(attachment);
    TEST_ASSERT_NOT_NULL(with_antennae);
    attachment[0] = 0x20;
    attachment[1] = 0x80;
    attachment[2] = 0xff;
    attachment[3] = 0xff;
    lobster_scene_set_artwork(scene, alpha, attachment, true);
    TEST_ASSERT_TRUE(lobster_scene_render(scene, pixels, LOBSTER_SURFACE_PIXELS, LOBSTER_IDLE, 0));
    lobster_scene_set_artwork(scene, alpha, attachment, false);
    TEST_ASSERT_TRUE(lobster_scene_render(scene, with_antennae, LOBSTER_SURFACE_PIXELS, LOBSTER_IDLE, 0));
    TEST_ASSERT_TRUE(memcmp(pixels, with_antennae, LOBSTER_SURFACE_PIXELS * sizeof(*pixels)) != 0);
    free(with_antennae);
    with_antennae = NULL;
    free(attachment);
    attachment = NULL;
    free(alpha);
    alpha = NULL;
    lobster_scene_destroy(scene);
    free(pixels);
    pixels = NULL;
}

static void write_test_png(const char *path, unsigned width, unsigned height, bool rgba,
                           uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    TEST_ASSERT_NOT_NULL(png);
    TEST_ASSERT_NOT_NULL(info);
    TEST_ASSERT_FALSE(setjmp(png_jmpbuf(png)));
    png_init_io(png, file);
    png_set_IHDR(png, info, width, height, 8, rgba ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    unsigned channels = rgba ? 4 : 3;
    uint8_t *row = malloc(width * channels);
    TEST_ASSERT_NOT_NULL(row);
    for (unsigned x = 0; x < width; ++x) {
        row[x * channels + 0] = r;
        row[x * channels + 1] = g;
        row[x * channels + 2] = b;
        if (rgba) {
            row[x * channels + 3] = a;
        }
    }
    for (unsigned y = 0; y < height; ++y) {
        png_write_row(png, row);
    }
    png_write_end(png, NULL);
    free(row);
    row = NULL;
    png_destroy_write_struct(&png, &info);
    TEST_ASSERT_EQUAL(0, fclose(file));
}

static void write_test_text(const char *path, const char *content)
{
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    size_t len = strlen(content);
    TEST_ASSERT_EQUAL(len, fwrite(content, 1, len, file));
    TEST_ASSERT_EQUAL(0, fclose(file));
}

static void assert_color_eq(uint32_t expected_hex, lv_color_t actual)
{
    lv_color_t expected = system_ui_color(expected_hex);
    TEST_ASSERT_EQUAL_UINT8(expected.red, actual.red);
    TEST_ASSERT_EQUAL_UINT8(expected.green, actual.green);
    TEST_ASSERT_EQUAL_UINT8(expected.blue, actual.blue);
}

TEST_CASE("scene theme optional palette, wallpaper ownership and real launcher theming", "[system_ui]")
{
    const char *root = claw_test_runner_root();
    char dir[192], path[256];
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, root));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_SYSTEM, root));
    snprintf(dir, sizeof(dir), "%s/themes", root);
    TEST_ASSERT_EQUAL(0, mkdir(dir, 0755));

    // Optional palette colors and valid 240x24 RGBA launcher header.
    snprintf(dir, sizeof(dir), "%s/themes/festive", root);
    TEST_ASSERT_EQUAL(0, mkdir(dir, 0755));
    snprintf(path, sizeof(path), "%s/background.png", dir);
    write_test_png(path, LOBSTER_BACKGROUND_SIDE, LOBSTER_BACKGROUND_SIDE, false, 0x00, 0x25, 0x24, 0xff);
    snprintf(path, sizeof(path), "%s/launcher_header.png", dir);
    write_test_png(path, SYSTEM_UI_LAUNCHER_HEADER_WIDTH, SYSTEM_UI_LAUNCHER_HEADER_HEIGHT, true, 0xf8, 0x59, 0x48, 0x80);
    snprintf(path, sizeof(path), "%s/theme.json", dir);
    write_test_text(path,
                    "{\"version\":1,\"id\":\"festive\",\"name\":\"Festive\",\"template\":\"scene\","
                    "\"palette\":{\"background\":\"#002524\",\"text\":\"#FFF4DF\",\"muted\":\"#A8D6CA\","
                    "\"surface\":\"#063B38\",\"border\":\"#287D76\"},"
                    "\"assets\":{\"background\":\"background.png\",\"launcher_header\":\"launcher_header.png\"}}");

    system_ui_home_theme_t theme = {0};
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("festive", 480, 480, &theme));
    TEST_ASSERT_EQUAL_HEX32(0x063b38, theme.palette.surface);
    TEST_ASSERT_EQUAL_HEX32(0x287d76, theme.palette.border);
    TEST_ASSERT_NOT_NULL(theme.launcher_header);
    TEST_ASSERT_EQUAL_UINT16(480, theme.launcher_header_width);
    TEST_ASSERT_EQUAL_UINT16(48, theme.launcher_header_height);
    const uint8_t *alpha = theme.launcher_header + (size_t)theme.launcher_header_width * theme.launcher_header_height * 2U;
    TEST_ASSERT_EQUAL_UINT8(0x80, alpha[0]);
    system_ui_home_theme_release(&theme);
    TEST_ASSERT_NULL(theme.launcher_header);
    TEST_ASSERT_EQUAL_UINT16(0, theme.launcher_header_width);
    TEST_ASSERT_EQUAL_UINT16(0, theme.launcher_header_height);

    // Theme omitting optional fields receives default colors.
    snprintf(dir, sizeof(dir), "%s/themes/minimal", root);
    TEST_ASSERT_EQUAL(0, mkdir(dir, 0755));
    snprintf(path, sizeof(path), "%s/background.png", dir);
    write_test_png(path, LOBSTER_BACKGROUND_SIDE, LOBSTER_BACKGROUND_SIDE, false, 0x08, 0x20, 0x38, 0xff);
    snprintf(path, sizeof(path), "%s/theme.json", dir);
    write_test_text(path,
                    "{\"version\":1,\"id\":\"minimal\",\"name\":\"Minimal\",\"template\":\"scene\","
                    "\"palette\":{\"text\":\"#FFFFFF\",\"muted\":\"#ABCDEF\"},"
                    "\"assets\":{\"background\":\"background.png\"}}");
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("minimal", 480, 480, &theme));
    TEST_ASSERT_EQUAL_HEX32(SYSTEM_UI_COLOR_SURFACE, theme.palette.surface);
    TEST_ASSERT_EQUAL_HEX32(SYSTEM_UI_COLOR_BORDER, theme.palette.border);
    TEST_ASSERT_NULL(theme.launcher_header);
    system_ui_home_theme_release(&theme);

    // Wrong launcher_header dimensions are rejected cleanly without leaks.
    snprintf(dir, sizeof(dir), "%s/themes/badhdr", root);
    TEST_ASSERT_EQUAL(0, mkdir(dir, 0755));
    snprintf(path, sizeof(path), "%s/background.png", dir);
    write_test_png(path, LOBSTER_BACKGROUND_SIDE, LOBSTER_BACKGROUND_SIDE, false, 0x08, 0x20, 0x38, 0xff);
    snprintf(path, sizeof(path), "%s/launcher_header.png", dir);
    write_test_png(path, 100, SYSTEM_UI_LAUNCHER_HEADER_HEIGHT, true, 0xf8, 0x59, 0x48, 0xff);
    snprintf(path, sizeof(path), "%s/theme.json", dir);
    write_test_text(path,
                    "{\"version\":1,\"id\":\"badhdr\",\"name\":\"Bad\",\"template\":\"scene\","
                    "\"palette\":{\"text\":\"#FFFFFF\",\"muted\":\"#ABCDEF\"},"
                    "\"assets\":{\"background\":\"background.png\",\"launcher_header\":\"launcher_header.png\"}}");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, system_ui_home_theme_load("badhdr", 480, 480, &theme));
    TEST_ASSERT_NULL(theme.launcher_header);

    // Optional show_antennae: omitted defaults to !head_attachment, explicit bool overrides, non-bool rejected.
    snprintf(dir, sizeof(dir), "%s/themes/hat_default", root);
    TEST_ASSERT_EQUAL(0, mkdir(dir, 0755));
    snprintf(path, sizeof(path), "%s/background.png", dir);
    write_test_png(path, LOBSTER_BACKGROUND_SIDE, LOBSTER_BACKGROUND_SIDE, false, 0x08, 0x20, 0x38, 0xff);
    snprintf(path, sizeof(path), "%s/head_attachment.png", dir);
    write_test_png(path, LOBSTER_ATTACHMENT_WIDTH, LOBSTER_ATTACHMENT_HEIGHT, true, 0xf8, 0x59, 0x48, 0xff);
    snprintf(path, sizeof(path), "%s/theme.json", dir);
    write_test_text(path,
                    "{\"version\":1,\"id\":\"hat_default\",\"name\":\"Hat\",\"template\":\"scene\","
                    "\"palette\":{\"text\":\"#FFFFFF\",\"muted\":\"#ABCDEF\"},"
                    "\"assets\":{\"background\":\"background.png\",\"head_attachment\":\"head_attachment.png\"}}");
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("hat_default", 480, 480, &theme));
    TEST_ASSERT_TRUE(theme.hide_antennae);
    system_ui_home_theme_release(&theme);

    write_test_text(path,
                    "{\"version\":1,\"id\":\"hat_default\",\"name\":\"Hat\",\"template\":\"scene\","
                    "\"palette\":{\"text\":\"#FFFFFF\",\"muted\":\"#ABCDEF\"},"
                    "\"assets\":{\"background\":\"background.png\",\"head_attachment\":\"head_attachment.png\"},"
                    "\"show_antennae\":true}");
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("hat_default", 480, 480, &theme));
    TEST_ASSERT_FALSE(theme.hide_antennae);
    system_ui_home_theme_release(&theme);

    write_test_text(path,
                    "{\"version\":1,\"id\":\"hat_default\",\"name\":\"Hat\",\"template\":\"scene\","
                    "\"palette\":{\"text\":\"#FFFFFF\",\"muted\":\"#ABCDEF\"},"
                    "\"assets\":{\"background\":\"background.png\"},"
                    "\"show_antennae\":false}");
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("hat_default", 480, 480, &theme));
    TEST_ASSERT_TRUE(theme.hide_antennae);
    system_ui_home_theme_release(&theme);

    write_test_text(path,
                    "{\"version\":1,\"id\":\"hat_default\",\"name\":\"Hat\",\"template\":\"scene\","
                    "\"palette\":{\"text\":\"#FFFFFF\",\"muted\":\"#ABCDEF\"},"
                    "\"assets\":{\"background\":\"background.png\"},"
                    "\"show_antennae\":\"yes\"}");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, system_ui_home_theme_load("hat_default", 480, 480, &theme));
    system_ui_home_theme_release(&theme);

    // Alternate scene theme with a distinct launcher_header for direct sceneA -> sceneB testing.
    snprintf(dir, sizeof(dir), "%s/themes/festive_alt", root);
    TEST_ASSERT_EQUAL(0, mkdir(dir, 0755));
    snprintf(path, sizeof(path), "%s/background.png", dir);
    write_test_png(path, LOBSTER_BACKGROUND_SIDE, LOBSTER_BACKGROUND_SIDE, false, 0x10, 0x18, 0x30, 0xff);
    snprintf(path, sizeof(path), "%s/launcher_header.png", dir);
    write_test_png(path, SYSTEM_UI_LAUNCHER_HEADER_WIDTH, SYSTEM_UI_LAUNCHER_HEADER_HEIGHT, true, 0x20, 0xaa, 0xff, 0xcc);
    snprintf(path, sizeof(path), "%s/theme.json", dir);
    write_test_text(path,
                    "{\"version\":1,\"id\":\"festive_alt\",\"name\":\"Alt\",\"template\":\"scene\","
                    "\"palette\":{\"background\":\"#101830\",\"text\":\"#112233\",\"muted\":\"#445566\","
                    "\"surface\":\"#DDEEFF\",\"border\":\"#99AACC\"},"
                    "\"assets\":{\"background\":\"background.png\",\"launcher_header\":\"launcher_header.png\"}}");

    // Switch classic -> festive -> festive_alt -> minimal -> clock -> festive across 2 launcher pages.
    s_mock_app_count = 11;
    lv_init();
    lv_display_t *display = lv_display_create(480, 480);
    TEST_ASSERT_NOT_NULL(display);
    lv_display_set_buffers(display, s_display_buffer, NULL, sizeof(s_display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, refresh_done);
    init_home_fixture(480, 480, true);
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_create_locked(&s_home));
    TEST_ASSERT_NULL(s_home.wallpaper);
    TEST_ASSERT_EQUAL_UINT(11, system_ui_launcher_app_count(&s_home.launcher));
    TEST_ASSERT_EQUAL_UINT(2, s_home.launcher.page_count);
    TEST_ASSERT_NOT_NULL(s_home.launcher.pages[0].decor_image);
    TEST_ASSERT_NOT_NULL(s_home.launcher.pages[1].decor_image);
    TEST_ASSERT_EQUAL_STRING("1/2", lv_label_get_text(s_home.launcher.pages[0].page_label));
    TEST_ASSERT_EQUAL_STRING("2/2", lv_label_get_text(s_home.launcher.pages[1].page_label));
    TEST_ASSERT_TRUE(lv_obj_has_flag(s_home.launcher.pages[0].decor_image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_UINT8(LV_OPA_TRANSP, lv_obj_get_style_bg_opa(s_home.launcher.apps->title_label, 0));
    TEST_ASSERT_TRUE(lv_obj_has_flag(s_home.launcher.pages[1].decor_image, LV_OBJ_FLAG_HIDDEN));

    system_ui_home_theme_t next = {0};
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("festive", 480, 480, &next));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_commit_theme_locked(&s_home, &next));
    system_ui_home_theme_release(&next);
    TEST_ASSERT_NOT_NULL(s_home.wallpaper);
    TEST_ASSERT_EQUAL_UINT(0, lv_obj_get_index(s_home.wallpaper));
    TEST_ASSERT_FALSE(lv_obj_has_flag(s_home.launcher.pages[0].decor_image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_FALSE(lv_obj_has_flag(s_home.launcher.pages[1].decor_image, LV_OBJ_FLAG_HIDDEN));
    assert_color_eq(0x063b38, lv_obj_get_style_bg_color(s_home.launcher.apps->icon_box, 0));
    assert_color_eq(0x287d76, lv_obj_get_style_border_color(s_home.launcher.apps->icon_box, 0));
    assert_color_eq(0xfff4df, lv_obj_get_style_text_color(s_home.launcher.apps->title_label, 0));
    TEST_ASSERT_EQUAL_UINT8(LV_OPA_60, lv_obj_get_style_bg_opa(s_home.launcher.apps->title_label, 0));
    assert_color_eq(0xfff4df, lv_obj_get_style_bg_color(s_home.launcher.apps->card, LV_STATE_PRESSED));
    assert_color_eq(0xa8d6ca, lv_obj_get_style_text_color(s_home.launcher.pages[1].page_label, 0));

    // Direct sceneA -> sceneB switch updates decode-scaled 1:1 header_dsc, card pressed color, and both pages.
    TEST_ASSERT_EQUAL_UINT32(480U, s_home.launcher.header_dsc.header.w);
    TEST_ASSERT_EQUAL_UINT32(48U, s_home.launcher.header_dsc.header.h);
    TEST_ASSERT_EQUAL_UINT32(LV_SCALE_NONE, lv_image_get_scale(s_home.launcher.pages[1].decor_image));
    uint8_t *prev_header_copy = malloc(s_home.launcher.header_dsc.data_size);
    TEST_ASSERT_NOT_NULL(prev_header_copy);
    size_t prev_header_size = s_home.launcher.header_dsc.data_size;
    memcpy(prev_header_copy, s_home.launcher.header_dsc.data, prev_header_size);

    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("festive_alt", 480, 480, &next));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_commit_theme_locked(&s_home, &next));
    system_ui_home_theme_release(&next);
    TEST_ASSERT_NOT_NULL(s_home.launcher.header_dsc.data);
    TEST_ASSERT_EQUAL_UINT32(480U, s_home.launcher.header_dsc.header.w);
    TEST_ASSERT_EQUAL_UINT32(48U, s_home.launcher.header_dsc.header.h);
    TEST_ASSERT_EQUAL_UINT32(LV_SCALE_NONE, lv_image_get_scale(s_home.launcher.pages[1].decor_image));
    TEST_ASSERT_EQUAL_PTR(&s_home.launcher.header_dsc, lv_image_get_src(s_home.launcher.pages[1].decor_image));
    TEST_ASSERT_EQUAL_UINT32(prev_header_size, s_home.launcher.header_dsc.data_size);
    TEST_ASSERT_TRUE(memcmp(prev_header_copy, s_home.launcher.header_dsc.data, prev_header_size) != 0);
    free(prev_header_copy);
    prev_header_copy = NULL;
    assert_color_eq(0xddeeff, lv_obj_get_style_bg_color(s_home.launcher.apps->icon_box, 0));
    assert_color_eq(0x112233, lv_obj_get_style_bg_color(s_home.launcher.apps->card, LV_STATE_PRESSED));

    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("minimal", 480, 480, &next));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_commit_theme_locked(&s_home, &next));
    system_ui_home_theme_release(&next);
    TEST_ASSERT_NOT_NULL(s_home.wallpaper);
    TEST_ASSERT_TRUE(lv_obj_has_flag(s_home.launcher.pages[0].decor_image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_UINT8(LV_OPA_60, lv_obj_get_style_bg_opa(s_home.launcher.apps->title_label, 0));
    TEST_ASSERT_TRUE(lv_obj_has_flag(s_home.launcher.pages[1].decor_image, LV_OBJ_FLAG_HIDDEN));
    assert_color_eq(SYSTEM_UI_COLOR_SURFACE, lv_obj_get_style_bg_color(s_home.launcher.apps->icon_box, 0));
    assert_color_eq(SYSTEM_UI_COLOR_BORDER, lv_obj_get_style_border_color(s_home.launcher.apps->icon_box, 0));

    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("clock", 480, 480, &next));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_commit_theme_locked(&s_home, &next));
    system_ui_home_theme_release(&next);
    TEST_ASSERT_NULL(s_home.wallpaper);
    TEST_ASSERT_FALSE(system_ui_scene_view_has_character(&s_home.scene_view));
    TEST_ASSERT_TRUE(lv_obj_has_flag(s_home.launcher.pages[0].decor_image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_EQUAL_UINT8(LV_OPA_TRANSP, lv_obj_get_style_bg_opa(s_home.launcher.apps->title_label, 0));

    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("festive", 480, 480, &next));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_commit_theme_locked(&s_home, &next));
    system_ui_home_theme_release(&next);
    TEST_ASSERT_NOT_NULL(s_home.wallpaper);
    TEST_ASSERT_FALSE(lv_obj_has_flag(s_home.launcher.pages[0].decor_image, LV_OBJ_FLAG_HIDDEN));
    TEST_ASSERT_FALSE(lv_obj_has_flag(s_home.launcher.pages[1].decor_image, LV_OBJ_FLAG_HIDDEN));

    system_ui_home_delete_locked(&s_home);
    system_ui_home_theme_release(&s_home.theme);
    lv_display_delete(display);
    lv_deinit();

    // Verify scene theme loading, launcher header layout, and network QR across board resolutions.
    s_mock_app_count = 1;
    static const struct {
        int32_t width;
        int32_t height;
    } panels[] = {
        {240, 240}, {284, 240}, {320, 240}, {240, 320}, {480, 480}, {800, 480}, {1024, 600}, {1280, 720},
    };
    for (size_t i = 0; i < sizeof(panels) / sizeof(panels[0]); ++i) {
        int32_t w = panels[i].width;
        int32_t h = panels[i].height;
        int32_t short_side = system_ui_min_i32(w, h);

        lv_init();
        lv_display_t *panel_display = lv_display_create(w, h);
        TEST_ASSERT_NOT_NULL(panel_display);
        lv_display_set_buffers(panel_display, s_display_buffer, NULL, sizeof(s_display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(panel_display, refresh_done);
        init_home_fixture((uint32_t)w, (uint32_t)h, true);
        s_home.network = (system_ui_network_snapshot_t) {
            .ap_credentials_available = true,
            .ap_ssid = "ESP-Claw",
            .ap_ip = "192.168.4.1",
            .ap_password = "secret",
        };
        TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_theme_load("festive", (uint32_t)w, (uint32_t)h, &s_home.theme));
        TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_create_locked(&s_home));
        TEST_ASSERT_NOT_NULL(s_home.theme.launcher_header);

        uint32_t side = (uint32_t)system_ui_max_i32(w, h);
        uint32_t expected_h = (SYSTEM_UI_LAUNCHER_HEADER_HEIGHT * side + SYSTEM_UI_LAUNCHER_HEADER_WIDTH - 1U) /
                              SYSTEM_UI_LAUNCHER_HEADER_WIDTH;
        bool expect_prescaled = (uint64_t)w * expected_h * 3U <= (256U * 1024U);
        lv_tileview_set_tile(s_home.tileview, s_home.launcher.pages[0].tile, LV_ANIM_OFF);
        lv_obj_update_layout(s_home.screen);
        lv_obj_t *decor = s_home.launcher.pages[0].decor_image;
        lv_obj_t *page_label = s_home.launcher.pages[0].page_label;
        TEST_ASSERT_LESS_THAN_INT32(lv_obj_get_index(page_label), lv_obj_get_index(decor));
        lv_area_t decor_area;
        lv_obj_get_coords(decor, &decor_area);
        TEST_ASSERT_EQUAL_INT32(0, decor_area.y1);
        if (expect_prescaled) {
            TEST_ASSERT_EQUAL_UINT16((uint16_t)w, s_home.theme.launcher_header_width);
            TEST_ASSERT_EQUAL_UINT16((uint16_t)expected_h, s_home.theme.launcher_header_height);
            TEST_ASSERT_EQUAL_UINT32(LV_SCALE_NONE, lv_image_get_scale(decor));
            TEST_ASSERT_EQUAL_INT32(0, decor_area.x1);
            TEST_ASSERT_EQUAL_INT32(w - 1, decor_area.x2);
        } else {
            TEST_ASSERT_EQUAL_UINT16(SYSTEM_UI_LAUNCHER_HEADER_WIDTH, s_home.theme.launcher_header_width);
            TEST_ASSERT_EQUAL_UINT16(SYSTEM_UI_LAUNCHER_HEADER_HEIGHT, s_home.theme.launcher_header_height);
            TEST_ASSERT_GREATER_THAN_UINT32(LV_SCALE_NONE, lv_image_get_scale(decor));
        }
        lv_tileview_set_tile(s_home.tileview, s_home.home_tile, LV_ANIM_OFF);

        system_ui_home_set_network_card_open_locked(&s_home, true);
        lv_obj_update_layout(s_home.screen);
        TEST_ASSERT_TRUE(system_ui_home_is_network_card_open(&s_home));
        TEST_ASSERT_GREATER_THAN_INT32(0, s_home.network_view.qr_side);
        TEST_ASSERT_LESS_OR_EQUAL_INT32(w, s_home.network_view.qr_side);
        if (short_side >= 480) {
            TEST_ASSERT_GREATER_THAN_INT32(192, s_home.network_view.qr_side);
        }
        lv_area_t qr_area, name_area, addr_area;
        lv_obj_get_coords(s_home.network_view.qr, &qr_area);
        lv_obj_get_coords(s_home.network_view.name, &name_area);
        lv_obj_get_coords(s_home.network_view.address, &addr_area);
        TEST_ASSERT_TRUE(qr_area.x1 >= 0 && qr_area.x2 < w && qr_area.y1 >= 0 && qr_area.y2 < h);
        TEST_ASSERT_TRUE(name_area.x1 >= 0 && name_area.x2 < w && name_area.y1 >= 0 && name_area.y2 < h);
        TEST_ASSERT_TRUE(addr_area.x1 >= 0 && addr_area.x2 < w && addr_area.y1 >= 0 && addr_area.y2 < h);
        system_ui_home_set_network_card_open_locked(&s_home, false);

        system_ui_home_delete_locked(&s_home);
        system_ui_home_theme_release(&s_home.theme);
        lv_display_delete(panel_display);
        lv_deinit();
    }
}

TEST_CASE("home layouts, composed poses, QR toggle, launcher swipe, display ownership and clock fallback", "[system_ui]")
{
    lv_init();
    lv_display_t *display = lv_display_create(480, 480);
    TEST_ASSERT_NOT_NULL(display);
    lv_display_set_buffers(display, s_display_buffer, NULL, sizeof(s_display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, refresh_done);
    init_home_fixture(480, 480, true);
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_create_locked(&s_home));
    TEST_ASSERT_TRUE(system_ui_scene_view_has_character(&s_home.scene_view));
    lv_obj_t *caption = s_home.scene_view.caption;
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

    TEST_ASSERT_EQUAL(LV_DIR_HOR, lv_obj_get_scroll_dir(s_home.tileview));
    // Verify bidirectional drag reversal and elastic overscroll snap-back on the home tile.
    lv_indev_t *drag_indev = lv_indev_create();
    TEST_ASSERT_NOT_NULL(drag_indev);
    lv_indev_set_type(drag_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(drag_indev, display);
    lv_indev_set_read_cb(drag_indev, read_pointer);
    lv_indev_set_mode(drag_indev, LV_INDEV_MODE_EVENT);
    send_pointer(drag_indev, 300, 240, LV_INDEV_STATE_PRESSED);
    send_pointer(drag_indev, 200, 240, LV_INDEV_STATE_PRESSED);
    int32_t left_x = lv_obj_get_scroll_x(s_home.tileview);
    TEST_ASSERT_GREATER_THAN_INT32(0, left_x);
    lv_obj_t *lobster_img = lv_obj_get_child_by_type(s_home.home_tile, 0, &lv_image_class);
    TEST_ASSERT_NOT_NULL(lobster_img);
    const lv_image_dsc_t *scroll_src = lv_image_get_src(lobster_img);
    TEST_ASSERT_NOT_NULL(scroll_src);
    if (s_home.width >= 480) {
        // Scroll sprite crops away transparent padding around the character.
        TEST_ASSERT_LESS_THAN_INT32((int32_t)s_home.width, (int32_t)scroll_src->header.w);
        TEST_ASSERT_LESS_THAN_INT32((int32_t)s_home.height, (int32_t)scroll_src->header.h);
    }
    send_pointer(drag_indev, 260, 240, LV_INDEV_STATE_PRESSED);
    TEST_ASSERT_LESS_THAN_INT32(left_x, lv_obj_get_scroll_x(s_home.tileview));
    send_pointer(drag_indev, 380, 240, LV_INDEV_STATE_PRESSED);
    TEST_ASSERT_LESS_THAN_INT32(0, lv_obj_get_scroll_x(s_home.tileview));
    send_pointer(drag_indev, 380, 240, LV_INDEV_STATE_RELEASED);
    advance(600);
    TEST_ASSERT_EQUAL_INT32(0, lv_obj_get_scroll_x(s_home.tileview));
    const lv_image_dsc_t *settled_src = lv_image_get_src(lobster_img);
    TEST_ASSERT_NOT_NULL(settled_src);
    TEST_ASSERT_EQUAL_UINT32(LOBSTER_SURFACE_WIDTH, settled_src->header.w);
    TEST_ASSERT_EQUAL_UINT32(LOBSTER_SURFACE_HEIGHT, settled_src->header.h);
    // Hiding the home view while scrolling must release the cached scroll frame.
    system_ui_home_lobster_scroll_locked(s_home.scene_view.lobster, true);
    system_ui_scene_view_set_visible_locked(&s_home.scene_view, false);
    settled_src = lv_image_get_src(lobster_img);
    TEST_ASSERT_EQUAL_UINT32(LOBSTER_SURFACE_WIDTH, settled_src->header.w);
    system_ui_scene_view_set_visible_locked(&s_home.scene_view, true);
    lv_indev_delete(drag_indev);

    lv_tileview_set_tile(s_home.tileview, system_ui_launcher_first_tile(&s_home.launcher), LV_ANIM_OFF);
    TEST_ASSERT_EQUAL(LV_DIR_HOR, lv_obj_get_scroll_dir(s_home.tileview));
    unsigned reads = s_activity_reads;
    finish(SYSTEM_UI_AGENT_RESULT_SUCCEEDED);
    advance(50);
    TEST_ASSERT_EQUAL_UINT(reads, s_activity_reads);
    lv_tileview_set_tile(s_home.tileview, s_home.home_tile, LV_ANIM_OFF);
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(caption));
    s_display_exclusive = true;
    system_ui_home_sync_visibility_locked(&s_home);
    reads = s_activity_reads;
    advance(50);
    TEST_ASSERT_EQUAL_UINT(reads, s_activity_reads);
    s_display_exclusive = false;
    system_ui_home_sync_visibility_locked(&s_home);
    advance(50);
    TEST_ASSERT_GREATER_THAN(reads, s_activity_reads);

    s_framebuffer_oom = true;
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_reload_locked(&s_home));
    TEST_ASSERT_FALSE(system_ui_scene_view_has_character(&s_home.scene_view));
    TEST_ASSERT_GREATER_THAN(100, lv_obj_get_height(s_home.time_label));
    s_framebuffer_oom = false;
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_reload_locked(&s_home));
    TEST_ASSERT_TRUE(system_ui_scene_view_has_character(&s_home.scene_view));
    advance(50);
    TEST_ASSERT_EQUAL_STRING("Agent idle", lv_label_get_text(s_home.scene_view.caption));
    test_network_view(display);
    system_ui_network_snapshot_t ap_net = {
        .ap_credentials_available = true, .ap_ssid = "ESP-Claw", .ap_ip = "192.168.4.1", .ap_password = "secret",
    };
    system_ui_home_set_network_locked(&s_home, &ap_net);
    system_ui_home_set_network_card_open_locked(&s_home, true);
    TEST_ASSERT_TRUE(system_ui_home_is_network_card_open(&s_home));
    TEST_ASSERT_EQUAL_STRING("Hotspot: ESP-Claw", lv_label_get_text(s_home.network_view.name));
    TEST_ASSERT_EQUAL_STRING("Open http://192.168.4.1\nSet Wi-Fi in Basic Settings",
                             lv_label_get_text(s_home.network_view.address));
    TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_reload_locked(&s_home));
    TEST_ASSERT_TRUE(system_ui_home_is_network_card_open(&s_home));
    /* Without a loaded CJK font, Chinese falls back to English. */
    system_ui_home_apply_language_locked(&s_home, SYSTEM_UI_LANGUAGE_ZH_CN);
    TEST_ASSERT_EQUAL_STRING("Hotspot: ESP-Claw", lv_label_get_text(s_home.network_view.name));
    TEST_ASSERT_EQUAL_STRING("WIFI OFF  |  AP ESP-Claw", lv_label_get_text(s_home.status_label));
    /* Simulate a loaded CJK font to verify immediate localized date and status bar updates. */
    s_fonts.font = (lv_font_t *)lv_font_get_default();
    system_ui_home_apply_language_locked(&s_home, SYSTEM_UI_LANGUAGE_EN);
    system_ui_home_apply_language_locked(&s_home, SYSTEM_UI_LANGUAGE_ZH_CN);
    TEST_ASSERT_EQUAL_STRING("Wi-Fi 未连  |  热点 ESP-Claw", lv_label_get_text(s_home.status_label));
    TEST_ASSERT_NOT_NULL(strstr(lv_label_get_text(s_home.date_label), "月"));
    TEST_ASSERT_NOT_NULL(strstr(lv_label_get_text(s_home.date_label), "日"));
    system_ui_network_snapshot_t sta_net = {.sta_connected = true};
    system_ui_home_set_network_locked(&s_home, &sta_net);
    TEST_ASSERT_EQUAL_STRING("Wi-Fi 已连", lv_label_get_text(s_home.status_label));
    system_ui_home_apply_language_locked(&s_home, SYSTEM_UI_LANGUAGE_EN);
    TEST_ASSERT_EQUAL_STRING("WIFI ON", lv_label_get_text(s_home.status_label));
    TEST_ASSERT_NULL(strstr(lv_label_get_text(s_home.date_label), "月"));
    s_fonts.font = NULL;
    system_ui_home_delete_locked(&s_home);
    system_ui_home_theme_release(&s_home.theme);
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

TEST_CASE("launcher icon rounded RGB565A8 baking", "[system_ui]")
{
    enum {
        ICON_SIDE = 64,
        ICON_PIXELS = ICON_SIDE * ICON_SIDE,
        ICON_COLOR_BYTES = ICON_PIXELS * sizeof(uint16_t),
        ICON_RGB565A8_BYTES = ICON_COLOR_BYTES + ICON_PIXELS,
        ICON_RADIUS = 12,
    };
    const uint16_t fill_px = 0x3C9EU;
    uint16_t *src = malloc(ICON_COLOR_BYTES);
    uint8_t *out_of_place = calloc(1, ICON_RGB565A8_BYTES);
    uint8_t *in_place = calloc(1, ICON_RGB565A8_BYTES);
    TEST_ASSERT_NOT_NULL(src);
    TEST_ASSERT_NOT_NULL(out_of_place);
    TEST_ASSERT_NOT_NULL(in_place);

    for (size_t i = 0; i < ICON_PIXELS; ++i) {
        src[i] = fill_px;
    }
    memcpy(in_place, src, ICON_COLOR_BYTES);

    system_ui_launcher_bake_rounded_icon_rgb565a8(src, ICON_SIDE, ICON_RADIUS, out_of_place);
    system_ui_launcher_bake_rounded_icon_rgb565a8((const uint16_t *)in_place, ICON_SIDE, ICON_RADIUS, in_place);
    TEST_ASSERT_EQUAL_MEMORY(out_of_place, in_place, ICON_RGB565A8_BYTES);

    const uint16_t *px = (const uint16_t *)out_of_place;
    const uint8_t *alpha = out_of_place + ICON_COLOR_BYTES;
    size_t corners[] = {
        0,
        ICON_SIDE - 1,
        (ICON_SIDE - 1) * ICON_SIDE,
        (ICON_SIDE - 1) * ICON_SIDE + ICON_SIDE - 1,
    };
    for (size_t i = 0; i < sizeof(corners) / sizeof(corners[0]); ++i) {
        TEST_ASSERT_EQUAL_UINT8(0, alpha[corners[i]]);
        TEST_ASSERT_EQUAL_HEX16(0, px[corners[i]]);
    }
    size_t center = (ICON_SIDE / 2) * ICON_SIDE + (ICON_SIDE / 2);
    TEST_ASSERT_EQUAL_UINT8(255, alpha[center]);
    TEST_ASSERT_EQUAL_HEX16(fill_px, px[center]);
    bool saw_aa = false;
    bool saw_border = false;
    for (size_t i = 0; i < ICON_PIXELS; ++i) {
        if (alpha[i] > 0 && alpha[i] < 255) {
            saw_aa = true;
        }
        if (alpha[i] == 255 && px[i] != fill_px) {
            saw_border = true;
        }
    }
    TEST_ASSERT_TRUE(saw_aa);
    TEST_ASSERT_TRUE(saw_border);

    // Oversized radius clamps cleanly to half the icon side.
    uint8_t *clamped_out = calloc(1, ICON_RGB565A8_BYTES);
    TEST_ASSERT_NOT_NULL(clamped_out);
    system_ui_launcher_bake_rounded_icon_rgb565a8(src, ICON_SIDE, ICON_SIDE * 2, out_of_place);
    system_ui_launcher_bake_rounded_icon_rgb565a8(src, ICON_SIDE, ICON_SIDE / 2, clamped_out);
    TEST_ASSERT_EQUAL_MEMORY(clamped_out, out_of_place, ICON_RGB565A8_BYTES);
    free(clamped_out);
    clamped_out = NULL;

    system_ui_launcher_bake_rounded_icon_rgb565a8(src, ICON_SIDE, 0, out_of_place);
    for (size_t i = 0; i < ICON_PIXELS; ++i) {
        TEST_ASSERT_EQUAL_UINT8(255, alpha[i]);
    }
    TEST_ASSERT_EQUAL_HEX16(fill_px, px[center]);
    TEST_ASSERT_NOT_EQUAL(fill_px, px[0]);

    free(src);
    src = NULL;
    free(out_of_place);
    out_of_place = NULL;
    free(in_place);
    in_place = NULL;
}

static system_ui_launcher_app_t *find_launcher_app(const char *id)
{
    for (system_ui_launcher_app_t *app = s_home.launcher.apps; app; app = app->next) {
        if (strcmp(app->id, id) == 0) {
            return app;
        }
    }
    return NULL;
}

static void area_center(const lv_obj_t *obj, int32_t *out_x, int32_t *out_y)
{
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    *out_x = (area.x1 + area.x2) / 2;
    *out_y = (area.y1 + area.y2) / 2;
}

static void tap_obj_center(lv_indev_t *indev, const lv_obj_t *obj)
{
    int32_t x = 0;
    int32_t y = 0;
    area_center(obj, &x, &y);
    send_pointer(indev, x, y, LV_INDEV_STATE_PRESSED);
    send_pointer(indev, x, y, LV_INDEV_STATE_RELEASED);
    advance(20);
}

static void long_press_obj_center(lv_indev_t *indev, const lv_obj_t *obj)
{
    int32_t x = 0;
    int32_t y = 0;
    area_center(obj, &x, &y);
    send_pointer(indev, x, y, LV_INDEV_STATE_PRESSED);
    advance(600);
    send_pointer(indev, x, y, LV_INDEV_STATE_RELEASED);
    advance(20);
}

static void assert_area_in_screen(const lv_obj_t *obj, int32_t width, int32_t height)
{
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    TEST_ASSERT_TRUE(area.x1 >= 0 && area.x2 < width && area.y1 >= 0 && area.y2 < height);
}

TEST_CASE("launcher long press action card supports app info, two-step delete and page preservation", "[system_ui]")
{
    static const struct {
        int32_t width;
        int32_t height;
    } panels[] = {
        {480, 480},
        {320, 240},
    };
    for (size_t i = 0; i < sizeof(panels) / sizeof(panels[0]); ++i) {
        int32_t w = panels[i].width;
        int32_t h = panels[i].height;
        s_mock_app_count = 11;
        s_launcher_tap_calls = 0;
        s_launcher_remove_calls = 0;
        s_last_removed_id[0] = '\0';

        lv_init();
        lv_display_t *display = lv_display_create(w, h);
        TEST_ASSERT_NOT_NULL(display);
        lv_display_set_buffers(display, s_display_buffer, NULL, sizeof(s_display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(display, refresh_done);
        init_home_fixture((uint32_t)w, (uint32_t)h, true);
        TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_create_locked(&s_home));
        lv_tileview_set_tile(s_home.tileview, s_home.launcher.pages[0].tile, LV_ANIM_OFF);
        lv_obj_update_layout(s_home.screen);

        lv_indev_t *indev = lv_indev_create();
        TEST_ASSERT_NOT_NULL(indev);
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(indev, display);
        lv_indev_set_read_cb(indev, read_pointer);
        lv_indev_set_mode(indev, LV_INDEV_MODE_EVENT);

        // Short tap still launches the app normally.
        system_ui_launcher_app_t *readonly_app = find_launcher_app("app_01");
        TEST_ASSERT_NOT_NULL(readonly_app);
        tap_obj_center(indev, readonly_app->card);
        TEST_ASSERT_EQUAL_UINT(1, s_launcher_tap_calls);
        TEST_ASSERT_FALSE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));

        // Long-press a read-only system app: no delete button, release does not launch.
        TEST_ASSERT_FALSE(readonly_app->removable);
        long_press_obj_center(indev, readonly_app->card);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        TEST_ASSERT_EQUAL_UINT(1, s_launcher_tap_calls);
        TEST_ASSERT_NULL(s_home.launcher_menu.delete_btn);
        assert_area_in_screen(s_home.launcher_menu.card, w, h);

        // Tapping non-button area inside the card must not dismiss the menu.
        lv_area_t inner_area;
        lv_obj_get_coords(s_home.launcher_menu.card, &inner_area);
        send_pointer(indev, inner_area.x1 + 4, inner_area.y1 + 4, LV_INDEV_STATE_PRESSED);
        send_pointer(indev, inner_area.x1 + 4, inner_area.y1 + 4, LV_INDEV_STATE_RELEASED);
        advance(20);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));

        // Switch inline to App Info and verify Close button dismisses cleanly.
        tap_obj_center(indev, s_home.launcher_menu.info_btn);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        TEST_ASSERT_TRUE(s_home.launcher_menu.showing_info);
        TEST_ASSERT_NOT_NULL(s_home.launcher_menu.info_body);
        TEST_ASSERT_NOT_NULL(strstr(lv_label_get_text(s_home.launcher_menu.info_body), "app_01"));
        TEST_ASSERT_NOT_NULL(strstr(lv_label_get_text(s_home.launcher_menu.info_body), "Built-in"));
        TEST_ASSERT_NOT_NULL(strstr(lv_label_get_text(s_home.launcher_menu.info_body), "Foreground"));
        assert_area_in_screen(s_home.launcher_menu.card, w, h);
        tap_obj_center(indev, s_home.launcher_menu.close_btn);
        TEST_ASSERT_FALSE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));

        // Dismiss by tapping outside the floating card on the scrim.
        long_press_obj_center(indev, readonly_app->card);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        lv_area_t card_area;
        lv_obj_get_coords(s_home.launcher_menu.card, &card_area);
        int32_t outside_x = card_area.x1 > 4 ? 2 : w - 3;
        int32_t outside_y = card_area.y1 > 4 ? 2 : h - 3;
        send_pointer(indev, outside_x, outside_y, LV_INDEV_STATE_PRESSED);
        send_pointer(indev, outside_x, outside_y, LV_INDEV_STATE_RELEASED);
        advance(20);
        TEST_ASSERT_FALSE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));

        // Long-press a removable background app and verify two-step inline confirmation.
        system_ui_launcher_app_t *removable_app = find_launcher_app("app_02");
        TEST_ASSERT_NOT_NULL(removable_app);
        TEST_ASSERT_TRUE(removable_app->removable);
        TEST_ASSERT_TRUE(removable_app->background);
        // Hide delete button when no removal callback is registered.
        system_ui_launcher_tap_cb_t saved_remove_cb = s_home.hooks.on_launcher_remove;
        s_home.hooks.on_launcher_remove = NULL;
        long_press_obj_center(indev, removable_app->card);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        TEST_ASSERT_NULL(s_home.launcher_menu.delete_btn);
        system_ui_launcher_menu_close_locked(&s_home.launcher_menu);
        s_home.hooks.on_launcher_remove = saved_remove_cb;

        long_press_obj_center(indev, removable_app->card);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        TEST_ASSERT_EQUAL_UINT(1, s_launcher_tap_calls);
        TEST_ASSERT_NOT_NULL(s_home.launcher_menu.delete_btn);
        TEST_ASSERT_EQUAL_STRING("Delete", lv_label_get_text(s_home.launcher_menu.delete_label));
        assert_area_in_screen(s_home.launcher_menu.card, w, h);

        // Verify Chinese label refresh in place before confirming deletion.
        system_ui_launcher_menu_set_language_locked(&s_home.launcher_menu, true);
        TEST_ASSERT_EQUAL_STRING("应用信息", lv_label_get_text(s_home.launcher_menu.info_label));
        TEST_ASSERT_EQUAL_STRING("删除", lv_label_get_text(s_home.launcher_menu.delete_label));
        system_ui_launcher_menu_set_language_locked(&s_home.launcher_menu, false);
        TEST_ASSERT_EQUAL_STRING("Delete", lv_label_get_text(s_home.launcher_menu.delete_label));

        tap_obj_center(indev, s_home.launcher_menu.delete_btn);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        TEST_ASSERT_TRUE(s_home.launcher_menu.confirm_delete);
        TEST_ASSERT_EQUAL_STRING("Confirm Delete", lv_label_get_text(s_home.launcher_menu.delete_label));
        TEST_ASSERT_EQUAL_UINT(0, s_launcher_remove_calls);

        tap_obj_center(indev, s_home.launcher_menu.delete_btn);
        TEST_ASSERT_FALSE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        TEST_ASSERT_EQUAL_UINT(1, s_launcher_remove_calls);
        TEST_ASSERT_EQUAL_STRING("app_02", s_last_removed_id);

        // Theme commit closes any open menu automatically.
        long_press_obj_center(indev, removable_app->card);
        TEST_ASSERT_TRUE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));
        system_ui_home_theme_t next_theme = {0};
        system_ui_home_theme_init_classic(&next_theme);
        TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_commit_theme_locked(&s_home, &next_theme));
        TEST_ASSERT_FALSE(system_ui_launcher_menu_is_open(&s_home.launcher_menu));

        if (w == 480 && h == 480) {
            TEST_ASSERT_GREATER_OR_EQUAL_UINT(2, s_home.launcher.page_count);
            lv_tileview_set_tile(s_home.tileview, s_home.launcher.pages[1].tile, LV_ANIM_OFF);
            TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_reload_locked(&s_home));
            TEST_ASSERT_EQUAL_PTR(s_home.launcher.pages[1].tile, lv_tileview_get_tile_active(s_home.tileview));

            // Shrinking back to one page clamps to the last remaining launcher page.
            s_mock_app_count = 4;
            TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_reload_locked(&s_home));
            TEST_ASSERT_EQUAL_UINT(1, s_home.launcher.page_count);
            TEST_ASSERT_EQUAL_PTR(s_home.launcher.pages[0].tile, lv_tileview_get_tile_active(s_home.tileview));

            // Removing all apps falls back cleanly to the home tile.
            s_mock_app_count = 0;
            TEST_ASSERT_EQUAL(ESP_OK, system_ui_home_reload_locked(&s_home));
            TEST_ASSERT_EQUAL_UINT(0, s_home.launcher.page_count);
            TEST_ASSERT_EQUAL_PTR(s_home.home_tile, lv_tileview_get_tile_active(s_home.tileview));
        }

        lv_indev_delete(indev);
        system_ui_home_delete_locked(&s_home);
        system_ui_home_theme_release(&s_home.theme);
        lv_display_delete(display);
        lv_deinit();
    }
}
