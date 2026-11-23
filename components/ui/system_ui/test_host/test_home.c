/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "lobster_playback.h"
#include "system_ui_private.h"

system_ui_state_t s_ui;
static system_ui_agent_activity_t agent;
static uint32_t now_ms;
static uint32_t random_number;
static unsigned activity_reads;
static bool framebuffer_oom;
static bool display_exclusive;
static bool snapshot_busy;
static uint16_t display_buffer[480 * 40];

uint32_t esp_random(void)
{
    return random_number;
}

int64_t esp_timer_get_time(void)
{
    return now_ms * INT64_C(1000);
}

void *heap_caps_malloc(size_t bytes, unsigned caps)
{
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(bytes == LOBSTER_SURFACE_PIXELS * sizeof(uint16_t));
    return framebuffer_oom ? NULL : malloc(bytes);
}

const char *esp_err_to_name(esp_err_t err)
{
    assert(err == ESP_ERR_NO_MEM);
    return "ESP_ERR_NO_MEM";
}

size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t length = strlen(src);
    if (size) {
        size_t copy = length < size ? length : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return length;
}

void display_service_set_default_screen_locked(lv_obj_t *screen) { (void)screen; }
bool display_service_has_exclusive_session(void) { return display_exclusive; }
esp_err_t system_ui_lock(void) { return ESP_OK; }
void system_ui_unlock(void) {}
void system_ui_load_screen_locked(lv_obj_t *screen) { lv_screen_load(screen); }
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
    ++activity_reads;
    if (snapshot_busy)
        return ESP_ERR_NOT_FINISHED;
    *out = agent;
    return ESP_OK;
}

static void advance(uint32_t elapsed_ms)
{
    now_ms += elapsed_ms;
    lv_tick_inc(elapsed_ms);
    lv_timer_handler();
}

static void refresh_done(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_display_flush_ready(display);
}

static void finish(system_ui_agent_result_t result)
{
    agent.phase = SYSTEM_UI_AGENT_IDLE;
    agent.last_result = result;
    agent.completed_at_us = esp_timer_get_time();
    ++agent.completion_seq;
}

static void test_playback(void)
{
    lobster_playback_t playback = {0};
    system_ui_agent_activity_t activity = {.phase = SYSTEM_UI_AGENT_IDLE};
    random_number = 25;
    lobster_playback_update(&playback, &activity, 0, esp_random);
    assert(playback.pose == LOBSTER_IDLE && playback.hello_at_us == 45000000);
    lobster_playback_update(&playback, &activity, 44999999, esp_random);
    assert(playback.pose == LOBSTER_IDLE);
    lobster_playback_update(&playback, &activity, 45000000, esp_random);
    assert(playback.pose == LOBSTER_HELLO);
    random_number = 0;
    lobster_playback_update(&playback, &activity, 46900000, esp_random);
    assert(playback.pose == LOBSTER_IDLE && playback.hello_at_us == 66900000);
    lobster_playback_update(&playback, &activity, 66900000, esp_random);
    assert(playback.pose == LOBSTER_HELLO);
    activity.phase = SYSTEM_UI_AGENT_WORKING;
    lobster_playback_update(&playback, &activity, 66950000, esp_random);
    assert(playback.pose == LOBSTER_WORK && playback.hello_at_us == 0);

    activity.phase = SYSTEM_UI_AGENT_IDLE;
    activity.last_result = SYSTEM_UI_AGENT_RESULT_SUCCEEDED;
    activity.completed_at_us = 67100000;
    activity.completion_seq = 1;
    lobster_playback_update(&playback, &activity, 67100000, esp_random);
    assert(playback.pose == LOBSTER_HAPPY);
    lobster_playback_update(&playback, &activity, 68100000, esp_random);
    assert(playback.pose == LOBSTER_HAPPY && playback.started_at_us == 67100000);
    activity.phase = SYSTEM_UI_AGENT_WORKING;
    activity.last_result = SYSTEM_UI_AGENT_RESULT_NONE;
    lobster_playback_update(&playback, &activity, 68150000, esp_random);
    assert(playback.pose == LOBSTER_WORK && playback.effect_until_us == 0);
}

static void test_character_bounds(void)
{
    lobster_scene_t *scene = lobster_scene_create();
    uint16_t *pixels = malloc(LOBSTER_SURFACE_PIXELS * sizeof(*pixels));
    assert(scene && pixels);
    assert(!lobster_scene_render(scene, pixels, LOBSTER_SURFACE_PIXELS - 1, LOBSTER_IDLE, 0));
    for (unsigned pose = 0; pose < LOBSTER_POSE_COUNT; ++pose) {
        for (unsigned frame = 0; frame < 200; ++frame) {
            assert(lobster_scene_render(scene, pixels, LOBSTER_SURFACE_PIXELS, pose, frame / 20.0f));
            for (unsigned x = 0; x < LOBSTER_SURFACE_WIDTH; ++x) {
                assert(pixels[x] == 0 && pixels[LOBSTER_SURFACE_PIXELS - LOBSTER_SURFACE_WIDTH + x] == 0);
            }
            for (unsigned y = 0; y < LOBSTER_SURFACE_HEIGHT; ++y) {
                assert(pixels[y * LOBSTER_SURFACE_WIDTH] == 0);
                assert(pixels[(y + 1) * LOBSTER_SURFACE_WIDTH - 1] == 0);
            }
        }
    }
    lobster_scene_destroy(scene);
    free(pixels);
}

static void check_composition(const char *directory, const char *pose)
{
    lv_draw_buf_t *snapshot = lv_snapshot_take(s_ui.home_screen, LV_COLOR_FORMAT_RGB565);
    assert(snapshot && snapshot->header.w == 480 && snapshot->header.h == 480);
    FILE *file = NULL;
    if (directory) {
        char path[1024];
        assert(snprintf(path, sizeof(path), "%s/%s.ppm", directory, pose) < (int)sizeof(path));
        file = fopen(path, "wb");
        assert(file);
        fputs("P6\n480 480\n255\n", file);
    }
    unsigned red_pixels = 0;
    for (unsigned y = 0; y < snapshot->header.h; ++y) {
        const uint16_t *row = (const uint16_t *)(snapshot->data + y * snapshot->header.stride);
        for (unsigned x = 0; x < snapshot->header.w; ++x) {
            unsigned red = ((row[x] >> 11) & 31) * 255 / 31;
            unsigned green = ((row[x] >> 5) & 63) * 255 / 63;
            unsigned blue = (row[x] & 31) * 255 / 31;
            if (red > 140 && red > green * 2 && red > blue * 2) {
                assert(x >= 80 && x < 400 && y >= 104 && y < 408);
                ++red_pixels;
            }
            if (file) {
                fputc(red, file);
                fputc(green, file);
                fputc(blue, file);
            }
        }
    }
    assert(red_pixels > 15000);
    if (file)
        assert(fclose(file) == 0);
    lv_draw_buf_destroy(snapshot);
}

static void test_home_layout(int32_t width, int32_t height, bool animated)
{
    lv_display_t *display = lv_display_create(width, height);
    assert(display);
    lv_display_set_default(display);
    lv_display_set_buffers(display, display_buffer, NULL, sizeof(display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, refresh_done);
    s_ui = (system_ui_state_t){.width = width, .height = height, .started = true, .get_agent_activity = read_agent};
    agent = (system_ui_agent_activity_t){.phase = SYSTEM_UI_AGENT_IDLE};
    assert(system_ui_create_home_locked() == ESP_OK);
    assert((s_ui.home_lobster != NULL) == animated);
    advance(50);

    if (animated) {
        lv_obj_t *caption = lv_obj_get_child(s_ui.home_tile, 1);
        assert(strcmp(lv_label_get_text(caption), "Agent idle") == 0);
        lv_area_t status_area, time_area, caption_area;
        lv_obj_get_coords(lv_obj_get_parent(s_ui.status_label), &status_area);
        lv_obj_get_coords(s_ui.time_label, &time_area);
        lv_obj_get_coords(caption, &caption_area);
        assert(caption_area.y2 < height && caption_area.x1 >= 0 && caption_area.x2 < width);
        assert(status_area.x2 < time_area.x1 || status_area.y2 < time_area.y1);
        int32_t header_bottom = system_ui_max_i32(status_area.y2, time_area.y2);

        lv_draw_buf_t *snapshot = lv_snapshot_take(s_ui.home_screen, LV_COLOR_FORMAT_RGB565);
        assert(snapshot && snapshot->header.w == width && snapshot->header.h == height);
        unsigned red_pixels = 0;
        for (int32_t y = 0; y < height; ++y) {
            const uint16_t *row = (const uint16_t *)(snapshot->data + y * snapshot->header.stride);
            for (int32_t x = 0; x < width; ++x) {
                uint16_t pixel = row[x];
                if ((pixel >> 11) > 18 && ((pixel >> 5) & 63) < 25 && (pixel & 31) < 13) {
                    assert(y > header_bottom && y < caption_area.y1 && x > 0 && x < width - 1);
                    ++red_pixels;
                }
            }
        }
        assert(red_pixels > 2500);
        lv_draw_buf_destroy(snapshot);
    }
    system_ui_delete_home_locked();
    lv_display_delete(display);
}

int main(int argc, char **argv)
{
    test_playback();
    test_character_bounds();

    const char *captures = argc > 1 ? argv[1] : NULL;
    lv_init();
    lv_display_t *display = lv_display_create(480, 480);
    assert(display);
    lv_display_set_buffers(display, display_buffer, NULL, sizeof(display_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, refresh_done);
    s_ui = (system_ui_state_t){.width = 480, .height = 480, .started = true, .get_agent_activity = read_agent};
    assert(system_ui_create_home_locked() == ESP_OK && s_ui.home_lobster);
    lv_obj_t *caption = lv_obj_get_child(s_ui.home_tile, 1);
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent not ready") == 0);
    agent.phase = SYSTEM_UI_AGENT_IDLE;
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent idle") == 0);
    check_composition(captures, "idle");
    advance(20000);
    advance(650);
    check_composition(captures, "hello");

    agent.phase = SYSTEM_UI_AGENT_WORKING;
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent working") == 0);
    advance(200);
    check_composition(captures, "work");
    snapshot_busy = true;
    agent.phase = SYSTEM_UI_AGENT_WAITING;
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent working") == 0);
    snapshot_busy = false;
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Approval needed") == 0);
    agent.phase = SYSTEM_UI_AGENT_WORKING;
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent working") == 0);
    finish(SYSTEM_UI_AGENT_RESULT_SUCCEEDED);
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent finished") == 0);
    advance(650);
    check_composition(captures, "happy");
    advance(1100);
    assert(strcmp(lv_label_get_text(caption), "Agent idle") == 0);
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent idle") == 0);
    finish(SYSTEM_UI_AGENT_RESULT_FAILED);
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent failed") == 0);
    finish(SYSTEM_UI_AGENT_RESULT_CANCELLED);
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent cancelled") == 0);

    lv_tileview_set_tile(s_ui.tileview, s_ui.launcher_first_tile, LV_ANIM_OFF);
    unsigned reads = activity_reads;
    finish(SYSTEM_UI_AGENT_RESULT_SUCCEEDED);
    advance(50);
    assert(activity_reads == reads);
    lv_tileview_set_tile(s_ui.tileview, s_ui.home_tile, LV_ANIM_OFF);
    advance(50);
    assert(strcmp(lv_label_get_text(caption), "Agent idle") == 0);
    display_exclusive = true;
    s_ui.jobs_visible = true;
    reads = activity_reads;
    advance(50);
    assert(activity_reads == reads);
    display_exclusive = false;
    advance(50);
    assert(activity_reads == reads);
    s_ui.jobs_visible = false;

    framebuffer_oom = true;
    assert(system_ui_reload_home() == ESP_OK && !s_ui.home_lobster);
    assert(lv_obj_get_height(s_ui.time_label) > 100);
    framebuffer_oom = false;
    assert(system_ui_reload_home() == ESP_OK && s_ui.home_lobster);
    advance(50);
    assert(strcmp(lv_label_get_text(lv_obj_get_child(s_ui.home_tile, 1)), "Agent idle") == 0);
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
    puts("PASS: home layouts, four composed poses, display ownership and clock fallback");
    return 0;
}
