/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <inttypes.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lobster_playback.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#define HOME_LOBSTER_FRAME_MS 50
#define HOME_LOBSTER_MIN_PANEL_SIDE 240
#define HOME_LOBSTER_MAX_SCALE (LV_SCALE_NONE * 2)
#define HOME_LOBSTER_CAPTION_INSET_PCT 12
#define HOME_LOBSTER_CAPTION_MAX_WIDTH 400
#define HOME_LOBSTER_SAMPLE_US INT64_C(5000000)

struct system_ui_home_lobster_t {
    lobster_scene_t *scene;
    uint16_t *pixels;
    lv_image_dsc_t source;
    lv_obj_t *image;
    lv_obj_t *caption;
    lv_timer_t *timer;
    lobster_playback_t playback;
#if CONFIG_APP_AGENT_EVENT_LOG
    lv_display_t *display;
    int64_t sample_start_us;
    uint32_t presented_frames;
    bool frame_pending;
    bool sample_reported;
#endif
};

static const char *const captions[] = {
    [LOBSTER_CAPTION_NOT_READY] = "Agent not ready",
    [LOBSTER_CAPTION_IDLE] = "Agent idle",
    [LOBSTER_CAPTION_WORKING] = "Agent working",
    [LOBSTER_CAPTION_WAITING] = "Approval needed",
    [LOBSTER_CAPTION_SUCCEEDED] = "Agent finished",
    [LOBSTER_CAPTION_FAILED] = "Agent failed",
    [LOBSTER_CAPTION_CANCELLED] = "Agent cancelled",
    [LOBSTER_CAPTION_INTERRUPTED] = "Agent interrupted",
};

#if CONFIG_APP_AGENT_EVENT_LOG
static const char *const poses[] = {"IDLE", "HELLO", "WORK", "HAPPY"};

static void frame_presented(lv_event_t *event)
{
    system_ui_home_lobster_handle_t view = lv_event_get_user_data(event);
    if (!view->frame_pending || view->sample_reported)
        return;
    view->frame_pending = false;

    int64_t now_us = esp_timer_get_time();
    if (!view->sample_start_us) {
        view->sample_start_us = now_us;
        return;
    }
    ++view->presented_frames;
    int64_t elapsed = now_us - view->sample_start_us;
    if (elapsed >= HOME_LOBSTER_SAMPLE_US) {
        uint32_t fps_x10 = (uint32_t)(view->presented_frames * INT64_C(10000000) / elapsed);
        ESP_LOGI(SYSTEM_UI_TAG, "Home lobster presented %" PRIu32 ".%" PRIu32 " fps, RGB565 buffer=%" PRIu32 " bytes",
                 fps_x10 / 10, fps_x10 % 10, view->source.data_size);
        view->sample_reported = true;
    }
}
#endif

void system_ui_home_lobster_hide_locked(void)
{
    system_ui_home_lobster_handle_t view = s_ui.home_lobster;
    if (!view)
        return;
    view->playback.visible = false;
#if CONFIG_APP_AGENT_EVENT_LOG
    view->frame_pending = false;
    view->sample_start_us = 0;
    view->presented_frames = 0;
    view->sample_reported = false;
#endif
}

static void home_unloaded(lv_event_t *event)
{
    (void)event;
    system_ui_home_lobster_hide_locked();
}

static void render_frame(lv_timer_t *timer)
{
    system_ui_home_lobster_handle_t view = lv_timer_get_user_data(timer);
    if (!s_ui.started || lv_obj_get_screen(view->image) != lv_screen_active() ||
            lv_tileview_get_tile_active(s_ui.tileview) != s_ui.home_tile || s_ui.jobs_visible ||
            display_service_has_exclusive_session()) {
        system_ui_home_lobster_hide_locked();
        return;
    }

    system_ui_agent_activity_t activity;
    esp_err_t err = s_ui.get_agent_activity(&activity, s_ui.agent_activity_ctx);
    // The snapshot can contain a just-finished turn, so sample the clock after the read.
    int64_t now_us = esp_timer_get_time();
    if (err == ESP_OK) {
        bool entering = !view->playback.visible;
        lobster_caption_t previous_caption = view->playback.caption;
#if CONFIG_APP_AGENT_EVENT_LOG
        lobster_pose_t previous_pose = view->playback.pose;
        int64_t previous_start = view->playback.started_at_us;
#endif
        lobster_playback_update(&view->playback, &activity, now_us, esp_random);
        if (entering || previous_caption != view->playback.caption)
            lv_label_set_text(view->caption, captions[view->playback.caption]);
#if CONFIG_APP_AGENT_EVENT_LOG
        if (entering || previous_pose != view->playback.pose || previous_start != view->playback.started_at_us)
            ESP_LOGI(SYSTEM_UI_TAG, "Home lobster %s (%s)", poses[view->playback.pose], captions[view->playback.caption]);
#endif
    }
    if (!view->playback.visible)
        return;

    float seconds = (float)(now_us - view->playback.started_at_us) / 1000000.0f;
    if (lobster_scene_render(view->scene, view->pixels, LOBSTER_SURFACE_PIXELS, view->playback.pose, seconds)) {
#if CONFIG_APP_AGENT_EVENT_LOG
        view->frame_pending = !view->sample_reported;
#endif
        lv_obj_invalidate(view->image);
    }
}

void system_ui_home_lobster_delete_locked(void)
{
    system_ui_home_lobster_handle_t view = s_ui.home_lobster;
    if (!view)
        return;
    s_ui.home_lobster = NULL;
    if (view->timer)
        lv_timer_delete(view->timer);
#if CONFIG_APP_AGENT_EVENT_LOG
    if (view->display)
        lv_display_remove_event_cb_with_user_data(view->display, frame_presented, view);
#endif
    if (view->caption)
        lv_obj_delete(view->caption);
    if (view->image) {
        lv_obj_delete(view->image);
        lv_image_cache_drop(&view->source);
    }
    free(view->pixels);
    lobster_scene_destroy(view->scene);
    free(view);
}

esp_err_t system_ui_home_lobster_create_locked(int32_t top, int32_t pad)
{
    int32_t short_side = system_ui_short_side_from(s_ui.width, s_ui.height);
    if (!s_ui.get_agent_activity || short_side < HOME_LOBSTER_MIN_PANEL_SIDE)
        return ESP_ERR_NOT_SUPPORTED;

    const lv_font_t *font = s_ui.font ? s_ui.font : lv_font_get_default();
    int32_t line_height = lv_font_get_line_height(font);
    int32_t caption_y = (int32_t)s_ui.height -
                        system_ui_max_i32(line_height + pad / 2,
                                          (int32_t)s_ui.height * HOME_LOBSTER_CAPTION_INSET_PCT / 100);
    int32_t bottom = caption_y - system_ui_clamp_i32(short_side / 30, 4, 16);
    int32_t available_width = (int32_t)s_ui.width - pad * 2;
    int32_t available_height = bottom - top;
    int32_t scale = system_ui_min_i32(available_width * LV_SCALE_NONE / LOBSTER_SURFACE_WIDTH,
                                     available_height * LV_SCALE_NONE / LOBSTER_SURFACE_HEIGHT);
    if (scale < LV_SCALE_NONE / 2)
        return ESP_ERR_NOT_SUPPORTED;

    system_ui_home_lobster_handle_t view = calloc(1, sizeof(*view));
    if (!view)
        return ESP_ERR_NO_MEM;
    s_ui.home_lobster = view;
    view->scene = lobster_scene_create();
    view->pixels = heap_caps_malloc(LOBSTER_SURFACE_PIXELS * sizeof(*view->pixels), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!view->scene || !view->pixels)
        goto no_memory;
    (void)lobster_scene_render(view->scene, view->pixels, LOBSTER_SURFACE_PIXELS, LOBSTER_IDLE, 0);

    view->source = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = LOBSTER_SURFACE_WIDTH,
            .h = LOBSTER_SURFACE_HEIGHT,
            .stride = LOBSTER_SURFACE_WIDTH * sizeof(*view->pixels),
        },
        .data_size = LOBSTER_SURFACE_PIXELS * sizeof(*view->pixels),
        .data = (const uint8_t *)view->pixels,
    };
    view->image = lv_image_create(s_ui.home_tile);
    if (!view->image)
        goto no_memory;
    lv_image_set_src(view->image, &view->source);
    lv_image_set_antialias(view->image, false);
    lv_image_set_scale(view->image, system_ui_min_i32(scale, HOME_LOBSTER_MAX_SCALE));
    lv_obj_align(view->image, LV_ALIGN_CENTER, 0, (top + bottom - (int32_t)s_ui.height) / 2);
    lv_obj_remove_flag(view->image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    view->caption = lv_label_create(s_ui.home_tile);
    if (!view->caption)
        goto no_memory;
    lv_label_set_text(view->caption, captions[LOBSTER_CAPTION_NOT_READY]);
    lv_obj_set_size(view->caption, system_ui_min_i32(available_width, HOME_LOBSTER_CAPTION_MAX_WIDTH), line_height);
    lv_label_set_long_mode(view->caption, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(view->caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(view->caption, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    system_ui_apply_font(view->caption);
    lv_obj_align(view->caption, LV_ALIGN_TOP_MID, 0, caption_y);

    view->timer = lv_timer_create(render_frame, HOME_LOBSTER_FRAME_MS, view);
    if (!view->timer)
        goto no_memory;
#if CONFIG_APP_AGENT_EVENT_LOG
    view->display = lv_obj_get_display(s_ui.home_screen);
    lv_display_add_event_cb(view->display, frame_presented, LV_EVENT_REFR_READY, view);
#endif
    lv_obj_add_event_cb(s_ui.home_screen, home_unloaded, LV_EVENT_SCREEN_UNLOAD_START, NULL);
    lv_obj_set_style_bg_color(s_ui.home_tile, lv_color_black(), 0);
    return ESP_OK;

no_memory:
    system_ui_home_lobster_delete_locked();
    return ESP_ERR_NO_MEM;
}
