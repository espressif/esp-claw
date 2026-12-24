/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

#define HOME_ANIMATION_TICK_MS 50
#define HOME_CAPTION_TICK_MS 250
#define HOME_CAPTION_MAX_WIDTH 400
#define HOME_CAPTION_CAPACITY 48

static const char *const captions_en[] = {
    [LOBSTER_CAPTION_NOT_READY] = "Agent not ready",
    [LOBSTER_CAPTION_IDLE] = "Agent idle",
    [LOBSTER_CAPTION_WORKING] = "Agent working",
    [LOBSTER_CAPTION_WAITING] = "Approval needed",
    [LOBSTER_CAPTION_SUCCEEDED] = "Agent finished",
    [LOBSTER_CAPTION_FAILED] = "Agent failed",
    [LOBSTER_CAPTION_CANCELLED] = "Agent cancelled",
    [LOBSTER_CAPTION_INTERRUPTED] = "Agent interrupted",
};

static const char *const captions_zh[] = {
    [LOBSTER_CAPTION_NOT_READY] = "助手未就绪",
    [LOBSTER_CAPTION_IDLE] = "助手空闲",
    [LOBSTER_CAPTION_WORKING] = "助手处理中",
    [LOBSTER_CAPTION_WAITING] = "等待确认",
    [LOBSTER_CAPTION_SUCCEEDED] = "已完成",
    [LOBSTER_CAPTION_FAILED] = "执行失败",
    [LOBSTER_CAPTION_CANCELLED] = "已取消",
    [LOBSTER_CAPTION_INTERRUPTED] = "已中断",
};

static const char *caption_text(lobster_caption_t caption)
{
    return system_ui_caption(captions_zh[caption], captions_en[caption]);
}

static void set_caption(system_ui_home_activity_t *view, lobster_caption_t caption, size_t active_subagents)
{
    if (caption == LOBSTER_CAPTION_WORKING && active_subagents > 0) {
        char text[HOME_CAPTION_CAPACITY];
        if (system_ui_use_zh_caption()) {
            snprintf(text, sizeof(text), "处理中 (%u 个子任务)", (unsigned)active_subagents);
        } else {
            snprintf(text, sizeof(text), "Working (%u %s)", (unsigned)active_subagents,
                     active_subagents == 1 ? "subagent" : "subagents");
        }
        lv_label_set_text(view->caption, text);
        return;
    }
    lv_label_set_text(view->caption, caption_text(caption));
}

void system_ui_home_activity_refresh_language_locked(void)
{
    system_ui_home_activity_t *view = &s_ui.home_activity;
    if (view->caption) {
        set_caption(view, view->playback.caption, view->caption_subagents);
    }
}

void system_ui_home_activity_set_visible_locked(bool visible)
{
    system_ui_home_activity_t *view = &s_ui.home_activity;
    bool pause = !visible || s_ui.home_network.qr;
    if (!view->timer || lv_timer_get_paused(view->timer) == pause) {
        return;
    }
    if (pause) {
        lv_timer_pause(view->timer);
        view->playback.visible = false;
#if CONFIG_APP_AGENT_EVENT_LOG
        system_ui_home_lobster_reset_sample_locked();
#endif
    } else {
        lv_timer_resume(view->timer);
        lv_timer_ready(view->timer);
    }
}

static void update_activity(lv_timer_t *timer)
{
    system_ui_home_activity_t *view = lv_timer_get_user_data(timer);
    if (!s_ui.started || s_ui.home_screen != lv_screen_active() ||
            lv_tileview_get_tile_active(s_ui.tileview) != s_ui.home_tile ||
            display_service_has_exclusive_session() || s_ui.home_network.qr) {
        system_ui_home_activity_set_visible_locked(false);
        return;
    }
    // Keep the last frame during dragging and snap-back without resetting playback.
    if (s_ui.home_lobster && lv_obj_is_scrolling(s_ui.tileview)) {
        return;
    }

    system_ui_agent_activity_t activity = {.phase = SYSTEM_UI_AGENT_IDLE};
    esp_err_t err = s_ui.get_agent_activity ? s_ui.get_agent_activity(&activity, s_ui.agent_activity_ctx) : ESP_OK;
    // The snapshot can contain a just-finished turn, so sample the clock after the read.
    int64_t now_us = esp_timer_get_time();
    if (err == ESP_OK) {
        bool entering = !view->playback.visible;
        lobster_caption_t previous_caption = view->playback.caption;
#if CONFIG_APP_AGENT_EVENT_LOG
        static const char *const poses[] = {"IDLE", "HELLO", "WORK", "HAPPY"};
        int64_t previous_start = view->playback.started_at_us;
#endif
        lobster_playback_update(&view->playback, &activity, now_us, s_ui.home_lobster ? esp_random : NULL);
        size_t shown_subagents = view->playback.caption == LOBSTER_CAPTION_WORKING ? activity.active_subagents : 0;
        if (entering || previous_caption != view->playback.caption || view->caption_subagents != shown_subagents) {
            set_caption(view, view->playback.caption, shown_subagents);
            view->caption_subagents = shown_subagents;
        }
#if CONFIG_APP_AGENT_EVENT_LOG
        if (s_ui.home_lobster && (entering || previous_start != view->playback.started_at_us)) {
            ESP_LOGI(SYSTEM_UI_TAG, "Home lobster %s (%s)", poses[view->playback.pose], captions_en[view->playback.caption]);
        }
#endif
    }
    if (s_ui.home_lobster && view->playback.visible) {
        system_ui_home_lobster_render_locked(&view->playback, now_us);
    }
}

static void set_animated_locked(bool animated)
{
    lv_timer_t *timer = s_ui.home_activity.timer;
    if (timer) {
        lv_timer_set_period(timer, animated ? HOME_ANIMATION_TICK_MS : HOME_CAPTION_TICK_MS);
        lv_timer_ready(timer);
    }
}

static esp_err_t create_activity_locked(int32_t caption_y, int32_t pad)
{
    system_ui_home_activity_t *view = &s_ui.home_activity;
    view->caption = lv_label_create(s_ui.home_tile);
    if (!view->caption) {
        return ESP_ERR_NO_MEM;
    }
    lv_label_set_text(view->caption, caption_text(LOBSTER_CAPTION_NOT_READY));
    int32_t line_height = lv_font_get_line_height(s_ui.font ? s_ui.font : lv_font_get_default());
    lv_obj_set_style_max_width(view->caption, system_ui_min_i32((int32_t)s_ui.width - pad * 2, HOME_CAPTION_MAX_WIDTH), 0);
    lv_obj_set_size(view->caption, LV_SIZE_CONTENT, line_height);
    lv_label_set_long_mode(view->caption, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(view->caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(view->caption, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    system_ui_apply_font(view->caption);
    lv_obj_align(view->caption, LV_ALIGN_TOP_MID, 0, caption_y);
    view->timer = lv_timer_create(update_activity, HOME_CAPTION_TICK_MS, view);
    if (!view->timer) {
        lv_obj_delete(view->caption);
        view->caption = NULL;
        return ESP_ERR_NO_MEM;
    }
    lv_timer_pause(view->timer);
    return ESP_OK;
}

static void home_scroll_frame(lv_event_t *event)
{
    lv_obj_t *tiles = lv_event_get_target_obj(event);
    int32_t x = lv_obj_get_scroll_x(tiles);
    // A throw also sends SCROLL_END before its snap animation finishes.
    bool moving = x > 0 && x < (int32_t)s_ui.width && lv_obj_is_scrolling(tiles);
    system_ui_home_lobster_scroll_locked(moving);
}

void system_ui_scene_delete_locked(void)
{
    system_ui_home_lobster_delete_locked();
    if (s_ui.tileview) {
        lv_obj_remove_event_cb(s_ui.tileview, home_scroll_frame);
    }
    if (s_ui.home_activity.timer) {
        lv_timer_delete(s_ui.home_activity.timer);
        s_ui.home_activity.timer = NULL;
    }
    // A failed live retry keeps the tile, so release its caption explicitly.
    if (s_ui.home_activity.caption) {
        lv_obj_delete(s_ui.home_activity.caption);
        s_ui.home_activity.caption = NULL;
    }
    s_ui.home_activity = (system_ui_home_activity_t) {
        0
    };
}

esp_err_t system_ui_scene_create_locked(const system_ui_home_layout_t *layout)
{
    if (!lv_obj_add_event_cb(s_ui.tileview, home_scroll_frame, LV_EVENT_SCROLL, NULL) ||
            !lv_obj_add_event_cb(s_ui.tileview, home_scroll_frame, LV_EVENT_SCROLL_END, NULL)) {
        lv_obj_remove_event_cb(s_ui.tileview, home_scroll_frame);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = create_activity_locked(layout->caption_y, layout->pad);
    if (err != ESP_OK) {
        lv_obj_remove_event_cb(s_ui.tileview, home_scroll_frame);
    }
    return err;
}

bool system_ui_scene_set_hidden_locked(bool card)
{
    system_ui_home_lobster_set_hidden_locked(card);
    if (s_ui.home_activity.caption) {
        lv_obj_set_flag(s_ui.home_activity.caption, LV_OBJ_FLAG_HIDDEN, card);
    }
    return s_ui.home_lobster != NULL;
}

void system_ui_scene_style_caption_locked(const system_ui_home_layout_t *layout, const lv_font_t *font, lv_color_t color, bool scene)
{
    if (s_ui.home_activity.caption) {
        int32_t line_h = lv_font_get_line_height(font);
        lv_obj_t *caption = s_ui.home_activity.caption;
        lv_obj_set_style_text_font(caption, font, 0);
        lv_obj_set_height(caption, line_h);
        lv_obj_set_style_text_color(caption, color, 0);
        // Keep the caption background transparent across all aspect ratios.
        lv_obj_set_style_pad_hor(caption, 0, 0);
        lv_obj_set_style_bg_opa(caption, LV_OPA_TRANSP, 0);
        int32_t y = scene ? system_ui_max_i32(layout->caption_y, (int32_t)s_ui.height - line_h - layout->pad / 2) : layout->caption_y;
        lv_obj_set_y(caption, y);
    }
}

esp_err_t system_ui_scene_apply_locked(const system_ui_home_layout_t *layout, system_ui_home_theme_t *theme, bool startup)
{
    esp_err_t err = ESP_OK;
    if (!system_ui_home_supports_scenes(s_ui.width, s_ui.height)) {
        theme->clock = true;
    }
    if (theme->clock) {
        system_ui_home_lobster_delete_locked();
    } else {
        // Retry transient setup failures on a later switch without hiding supported themes.
        bool retry = !s_ui.home_activity.timer;
        if (retry) {
            err = startup ? ESP_ERR_NO_MEM : system_ui_scene_create_locked(layout);
        }
        if (err == ESP_OK) {
            err = system_ui_home_lobster_configure_locked(layout->content_top, layout->content_bottom, layout->pad, theme);
        }
        if (err != ESP_OK && !startup) {
            if (retry) {
                system_ui_scene_delete_locked();
            }
            return err == ESP_ERR_NOT_SUPPORTED ? ESP_ERR_INVALID_SIZE : err;
        }
        if (err != ESP_OK && theme->background) {
            // Release the package cache before trying the smaller classic renderer.
            s_ui.home_package_error = err;
            system_ui_home_theme_release(theme);
            if (s_ui.home_activity.timer) {
                err = system_ui_home_lobster_configure_locked(layout->content_top, layout->content_bottom, layout->pad, theme);
            }
        }
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "Home scene unavailable: %s", esp_err_to_name(err));
        }
    }
    if (startup) {
        // Rebuilding can recover the renderer but not a discarded package.
        s_ui.home_theme_error = s_ui.home_package_error != ESP_OK ? s_ui.home_package_error : err;
    }
    set_animated_locked(s_ui.home_lobster != NULL);
    return ESP_OK;
}
