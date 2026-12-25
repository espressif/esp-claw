/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_lobster.h"

#include <inttypes.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "src/draw/sw/lv_draw_sw.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "system_ui_private.h"

#define HOME_LOBSTER_IDLE_FRAME_US INT64_C(200000)
#define HOME_LOBSTER_WORK_FRAME_US INT64_C(100000)
#define HOME_LOBSTER_US_PER_SECOND 1000000.0f
#define HOME_LOBSTER_MAX_SCALE (LV_SCALE_NONE * 2)
#define HOME_LOBSTER_SAMPLE_US INT64_C(5000000)

struct system_ui_home_lobster_t {
    lobster_scene_t *scene;
    uint16_t *pixels;
    lv_image_dsc_t source;
    lv_image_dsc_t scroll_source;
    uint32_t scroll_scale;
    lv_obj_t *image;
    lobster_pose_t rendered_pose;
    int64_t rendered_at_us;
    bool rendered_blinking;
#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
    lv_display_t *display;
    int64_t sample_start_us;
    uint32_t presented_frames;
    bool frame_pending;
    bool sample_reported;
#endif
};

#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
static void frame_presented(lv_event_t *event)
{
    system_ui_home_lobster_handle_t view = lv_event_get_user_data(event);
    if (!view->frame_pending || view->sample_reported) {
        return;
    }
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
        ESP_LOGI(SYSTEM_UI_TAG, "Home lobster presented %" PRIu32 ".%" PRIu32 " fps, sprite buffer=%" PRIu32 " bytes",
                 fps_x10 / 10, fps_x10 % 10, view->source.data_size);
        view->sample_reported = true;
    }
}

void system_ui_home_lobster_reset_sample_locked(system_ui_home_lobster_handle_t handle)
{
    if (handle) {
        handle->frame_pending = false;
        handle->sample_start_us = 0;
        handle->presented_frames = 0;
        handle->sample_reported = false;
    }
}
#endif

static void release_scroll_frame(system_ui_home_lobster_handle_t view)
{
    if (view->scroll_source.data) {
        lv_image_set_src(view->image, &view->source);
        lv_image_set_scale(view->image, view->scroll_scale);
        lv_image_cache_drop(&view->scroll_source);
        free((void *)view->scroll_source.data);
        view->scroll_source.data = NULL;
    }
    view->scroll_scale = 0;
}

void system_ui_home_lobster_scroll_locked(system_ui_home_lobster_handle_t handle, bool moving)
{
    if (!handle) {
        return;
    }
    if (!moving) {
        release_scroll_frame(handle);
        return;
    }
#if LV_USE_DRAW_SW && LV_DRAW_SW_SUPPORT_RGB565 && LV_DRAW_SW_SUPPORT_RGB565A8
    if (handle->scroll_scale || !handle->source.data) {
        return;
    }
    // One attempt per drag. Bound transient PSRAM to a 2x RGB565A8 sprite.
    uint32_t scale = lv_image_get_scale(handle->image);
    handle->scroll_scale = scale;
    if (scale <= LV_SCALE_NONE || scale > HOME_LOBSTER_MAX_SCALE) {
        return;
    }
    const int32_t cx = LOBSTER_SURFACE_WIDTH / 2;
    const int32_t cy = LOBSTER_SURFACE_HEIGHT / 2;
    const int32_t w = 2 * (cx * scale / LV_SCALE_NONE);
    const int32_t h = 2 * (cy * scale / LV_SCALE_NONE);
    size_t bytes = (size_t)w * (size_t)h * (sizeof(uint16_t) + sizeof(uint8_t));
    uint8_t *pixels = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) {
        return;
    }

    // Use LVGL's own pivot and nearest-neighbor transform once for the frozen pose.
    lv_draw_image_dsc_t draw;
    lv_draw_image_dsc_init(&draw);
    draw.scale_x = draw.scale_y = scale;
    draw.pivot = (lv_point_t) {
        cx, cy
    };
    draw.antialias = false;
    lv_area_t area = {cx - w / 2, cy - h / 2, cx + w / 2 - 1, cy + h / 2 - 1};
    const lv_image_header_t *src = &handle->source.header;
    lv_draw_sw_transform(&area, handle->source.data, src->w, src->h, src->stride, &draw, NULL, src->cf, pixels);
    handle->scroll_source = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565A8,
            .w = w,
            .h = h,
            .stride = w * sizeof(uint16_t),
        },
        .data = pixels,
        .data_size = bytes,
    };
    lv_image_set_scale(handle->image, LV_SCALE_NONE);
    lv_image_set_src(handle->image, &handle->scroll_source);
#endif
}

void system_ui_home_lobster_set_hidden_locked(system_ui_home_lobster_handle_t handle, bool hidden)
{
    if (handle && handle->image) {
        lv_obj_set_flag(handle->image, LV_OBJ_FLAG_HIDDEN, hidden);
    }
}

void system_ui_home_lobster_render_locked(system_ui_home_lobster_handle_t handle,
                                          const lobster_playback_t *playback,
                                          int64_t now_us)
{
    if (!handle || !playback) {
        return;
    }
    // Draw the latest pose without replaying missed frames.
    lobster_pose_t pose = playback->pose;
    int64_t elapsed_us = now_us - playback->started_at_us;
    float seconds = (float)elapsed_us / HOME_LOBSTER_US_PER_SECOND;
    bool blinking = lobster_scene_is_blinking(seconds);
    // A blink is shorter than one idle frame. Include the first open-eyed frame too.
    if (handle->rendered_pose == pose && !blinking && !handle->rendered_blinking && (pose == LOBSTER_IDLE || pose == LOBSTER_WORK)) {
        int64_t interval_us = pose == LOBSTER_IDLE ? HOME_LOBSTER_IDLE_FRAME_US : HOME_LOBSTER_WORK_FRAME_US;
        int64_t frame_start_us = now_us - elapsed_us % interval_us;
        if (handle->rendered_at_us >= frame_start_us) {
            return;
        }
    }
    if (lobster_scene_render(handle->scene, handle->pixels, LOBSTER_SURFACE_PIXELS, pose, seconds)) {
        handle->rendered_pose = pose;
        handle->rendered_at_us = now_us;
        handle->rendered_blinking = blinking;
#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
        handle->frame_pending = !handle->sample_reported;
#endif
        lv_obj_invalidate(handle->image);
    }
}

void system_ui_home_lobster_delete_locked(system_ui_home_lobster_handle_t *handle)
{
    if (!handle || !*handle) {
        return;
    }
    system_ui_home_lobster_handle_t view = *handle;
    *handle = NULL;
#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
    if (view->display) {
        lv_display_remove_event_cb_with_user_data(view->display, frame_presented, view);
        view->display = NULL;
    }
#endif
    if (view->image) {
        release_scroll_frame(view);
        lv_obj_delete(view->image);
        view->image = NULL;
        if (view->source.data) {
            lv_image_cache_drop(&view->source);
        }
    }
    lobster_scene_destroy(view->scene);
    view->scene = NULL;
    free(view->pixels);
    view->pixels = NULL;
    free(view);
}

static esp_err_t create_lobster_locked(system_ui_home_lobster_handle_t *handle, lv_obj_t *parent_tile)
{
    system_ui_home_lobster_handle_t view = calloc(1, sizeof(*view));
    if (!view) {
        return ESP_ERR_NO_MEM;
    }
    *handle = view;
    view->scene = lobster_scene_create();
    if (!view->scene) {
        goto no_memory;
    }
    view->image = lv_image_create(parent_tile);
    if (!view->image) {
        goto no_memory;
    }
    // Keep the touch layer above the image, including after a theme switch.
    lv_obj_move_to_index(view->image, 0);
    lv_image_set_antialias(view->image, false);
    lv_obj_remove_flag(view->image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
    view->display = lv_obj_get_display(parent_tile);
    if (view->display) {
        (void)lv_display_add_event_cb(view->display, frame_presented, LV_EVENT_REFR_READY, view);
    }
#endif
    return ESP_OK;

no_memory:
    system_ui_home_lobster_delete_locked(handle);
    return ESP_ERR_NO_MEM;
}

static esp_err_t prepare_surface_locked(system_ui_home_lobster_handle_t view, const system_ui_home_theme_t *theme)
{
    bool transparent = system_ui_home_theme_is_scene(theme);
    size_t bytes = LOBSTER_SURFACE_PIXELS * (sizeof(uint16_t) + (transparent ? sizeof(uint8_t) : 0));
    if (view->source.data_size != bytes) {
        // Prepare all fallible resources before detaching the previous sprite.
        uint16_t *pixels = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!pixels) {
            return ESP_ERR_NO_MEM;
        }
        if (view->source.data) {
            lv_image_cache_drop(&view->source);
        }
        view->source = (lv_image_dsc_t) {
            .header = {
                .magic = LV_IMAGE_HEADER_MAGIC,
                .cf = transparent ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565,
                .w = LOBSTER_SURFACE_WIDTH,
                .h = LOBSTER_SURFACE_HEIGHT,
                .stride = LOBSTER_SURFACE_WIDTH * sizeof(uint16_t),
            },
            .data_size = bytes,
            .data = (const uint8_t *)pixels,
        };
        lv_image_set_src(view->image, &view->source);
        lobster_scene_set_artwork(view->scene, NULL, NULL, false);
        free(view->pixels);
        view->pixels = NULL;
        view->pixels = pixels;
    }
    uint8_t *alpha = transparent ? (uint8_t *)(view->pixels + LOBSTER_SURFACE_PIXELS) : NULL;
    lobster_scene_set_artwork(view->scene, alpha, transparent ? theme->head_attachment : NULL, transparent && theme->hide_antennae);
    return ESP_OK;
}

esp_err_t system_ui_home_lobster_configure_locked(system_ui_home_lobster_handle_t *handle,
                                                  lv_obj_t *parent_tile,
                                                  uint32_t screen_w,
                                                  uint32_t screen_h,
                                                  int32_t top,
                                                  int32_t bottom,
                                                  int32_t pad,
                                                  const system_ui_home_theme_t *theme,
                                                  const lobster_playback_t *playback)
{
    if (!handle || !parent_tile || !theme) {
        return ESP_ERR_INVALID_ARG;
    }
    int32_t available_width = (int32_t)screen_w - pad * 2;
    int32_t scale = system_ui_min_i32(available_width * LV_SCALE_NONE / LOBSTER_SURFACE_WIDTH,
                                      (bottom - top) * LV_SCALE_NONE / LOBSTER_SURFACE_HEIGHT);
    if (system_ui_home_theme_is_scene(theme)) {
        int32_t scene_scale = system_ui_short_side_from(screen_w, screen_h) * LV_SCALE_NONE / LOBSTER_BACKGROUND_SIDE;
        scale = system_ui_min_i32(scale, scene_scale);
    } else {
        scale = system_ui_min_i32(scale, HOME_LOBSTER_MAX_SCALE);
    }
    int32_t offset = (top + bottom - (int32_t)screen_h) / 2;
    if (scale < LV_SCALE_NONE / 2) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    bool created = !*handle;
    if (created) {
        esp_err_t err = create_lobster_locked(handle, parent_tile);
        if (err != ESP_OK) {
            return err;
        }
    }
    system_ui_home_lobster_handle_t view = *handle;
    release_scroll_frame(view);
    esp_err_t err = prepare_surface_locked(view, theme);
    if (err != ESP_OK) {
        if (created) {
            system_ui_home_lobster_delete_locked(handle);
        }
        return err;
    }

    // Retain playback when changing costumes.
    lv_image_set_scale(view->image, scale);
    lv_obj_align(view->image, LV_ALIGN_CENTER, 0, offset);
    view->rendered_pose = LOBSTER_POSE_COUNT;
    int64_t now = esp_timer_get_time();
    const lobster_playback_t idle = {.pose = LOBSTER_IDLE, .started_at_us = now};
    system_ui_home_lobster_render_locked(view, (playback && playback->visible) ? playback : &idle, now);
    return ESP_OK;
}
