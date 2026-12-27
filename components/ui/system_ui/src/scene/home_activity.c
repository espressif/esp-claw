/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_activity.h"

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

static bool view_use_zh(const system_ui_home_scene_view_t *view)
{
    return view->env.use_zh && view->env.use_zh(view->env.host_ctx);
}

static void set_caption(system_ui_home_scene_view_t *view, lobster_caption_t caption, size_t active_subagents, bool zh)
{
    if (!view->caption) {
        return;
    }
    if (caption == LOBSTER_CAPTION_WORKING && active_subagents > 0) {
        char text[HOME_CAPTION_CAPACITY];
        if (zh) {
            snprintf(text, sizeof(text), "处理中 (%u 个子任务)", (unsigned)active_subagents);
        } else {
            snprintf(text, sizeof(text), "Working (%u %s)", (unsigned)active_subagents,
                     active_subagents == 1 ? "subagent" : "subagents");
        }
        lv_label_set_text(view->caption, text);
        return;
    }
    lv_label_set_text(view->caption, zh ? captions_zh[caption] : captions_en[caption]);
}

void system_ui_scene_view_refresh_language_locked(system_ui_home_scene_view_t *view, bool use_zh)
{
    if (view && view->caption) {
        set_caption(view, view->playback.caption, view->caption_subagents, use_zh);
    }
}

void system_ui_scene_view_set_visible_locked(system_ui_home_scene_view_t *view, bool visible)
{
    if (!view || !view->timer) {
        return;
    }
    bool pause = !visible || view->card_hidden;
    if (lv_timer_get_paused(view->timer) == pause) {
        return;
    }
    if (pause) {
        lv_timer_pause(view->timer);
        view->playback.visible = false;
        system_ui_home_lobster_scroll_locked(view->lobster, false);
#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
        system_ui_home_lobster_reset_sample_locked(view->lobster);
#endif
    } else {
        lv_timer_resume(view->timer);
        lv_timer_ready(view->timer);
    }
}

static void update_activity(lv_timer_t *timer)
{
    system_ui_home_scene_view_t *view = lv_timer_get_user_data(timer);
    bool visible = view->env.is_home_visible && view->env.is_home_visible(view->env.host_ctx);
    if (!visible || view->card_hidden) {
        system_ui_scene_view_set_visible_locked(view, false);
        return;
    }
    // Keep the last frame during dragging and snap-back without resetting playback.
    if (view->lobster && view->env.tileview && lv_obj_is_scrolling(view->env.tileview)) {
        return;
    }

    system_ui_agent_activity_t activity = {.phase = SYSTEM_UI_AGENT_IDLE};
    esp_err_t err = view->env.get_agent_activity
                    ? view->env.get_agent_activity(&activity, view->env.agent_activity_ctx) : ESP_OK;
    // The snapshot can contain a just-finished turn, so sample the clock after the read.
    int64_t now_us = esp_timer_get_time();
    if (err == ESP_OK) {
        bool entering = !view->playback.visible;
        lobster_caption_t previous_caption = view->playback.caption;
#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
        static const char *const poses[] = {"IDLE", "HELLO", "WORK", "HAPPY"};
        int64_t previous_start = view->playback.started_at_us;
#endif
        lobster_playback_update(&view->playback, &activity, now_us, view->lobster ? esp_random : NULL);
        size_t shown_subagents = view->playback.caption == LOBSTER_CAPTION_WORKING ? activity.active_subagents : 0;
        if (entering || previous_caption != view->playback.caption || view->caption_subagents != shown_subagents) {
            set_caption(view, view->playback.caption, shown_subagents, view_use_zh(view));
            view->caption_subagents = shown_subagents;
        }
#if CONFIG_SYSTEM_UI_DIAGNOSTIC_LOG
        if (view->lobster && (entering || previous_start != view->playback.started_at_us)) {
            ESP_LOGI(SYSTEM_UI_TAG, "Home lobster %s (%s)", poses[view->playback.pose], captions_en[view->playback.caption]);
        }
#endif
    }
    if (view->lobster && view->playback.visible) {
        system_ui_home_lobster_render_locked(view->lobster, &view->playback, now_us);
    }
}

static void set_animated_locked(system_ui_home_scene_view_t *view, bool animated)
{
    if (view->timer) {
        lv_timer_set_period(view->timer, animated ? HOME_ANIMATION_TICK_MS : HOME_CAPTION_TICK_MS);
        lv_timer_ready(view->timer);
    }
}

static esp_err_t create_activity_locked(system_ui_home_scene_view_t *view, int32_t caption_y, int32_t pad)
{
    view->caption = lv_label_create(view->env.home_tile);
    if (!view->caption) {
        return ESP_ERR_NO_MEM;
    }
    lv_label_set_text(view->caption, view_use_zh(view) ? captions_zh[LOBSTER_CAPTION_NOT_READY] : captions_en[LOBSTER_CAPTION_NOT_READY]);
    const lv_font_t *font = view->env.font ? view->env.font : lv_font_get_default();
    int32_t line_height = lv_font_get_line_height(font);
    lv_obj_set_style_max_width(view->caption, system_ui_min_i32((int32_t)view->env.screen_w - pad * 2, HOME_CAPTION_MAX_WIDTH), 0);
    lv_obj_set_size(view->caption, LV_SIZE_CONTENT, line_height);
    lv_label_set_long_mode(view->caption, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(view->caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(view->caption, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_font(view->caption, font, 0);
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
    system_ui_home_scene_view_t *view = lv_event_get_user_data(event);
    lv_obj_t *tiles = lv_event_get_target_obj(event);
    int32_t x = lv_obj_get_scroll_x(tiles);
    // A throw also sends SCROLL_END before its snap animation finishes.
    // Release at x == 0 only on SCROLL_END so reversing across x == 0 keeps the scroll frame.
    bool ended = lv_event_get_code(event) == LV_EVENT_SCROLL_END;
    bool moving = !view->card_hidden && (!ended || x != 0) && x < (int32_t)view->env.screen_w && lv_obj_is_scrolling(tiles);
    system_ui_home_lobster_scroll_locked(view->lobster, moving);
}

void system_ui_scene_view_delete_locked(system_ui_home_scene_view_t *view)
{
    if (!view) {
        return;
    }
    system_ui_home_lobster_delete_locked(&view->lobster);
    if (view->env.tileview) {
        lv_obj_remove_event_cb_with_user_data(view->env.tileview, home_scroll_frame, view);
    }
    if (view->timer) {
        lv_timer_delete(view->timer);
        view->timer = NULL;
    }
    // A failed live retry keeps the tile, so release its caption explicitly.
    if (view->caption) {
        lv_obj_delete(view->caption);
        view->caption = NULL;
    }
    *view = (system_ui_home_scene_view_t) {
        0
    };
}

esp_err_t system_ui_scene_view_create_locked(system_ui_home_scene_view_t *view,
                                             const system_ui_scene_view_env_t *env,
                                             const system_ui_home_layout_t *layout)
{
    if (!view || !env || !env->tileview || !env->home_tile || !layout) {
        return ESP_ERR_INVALID_ARG;
    }
    view->env = *env;
    if (!lv_obj_add_event_cb(env->tileview, home_scroll_frame, LV_EVENT_SCROLL, view) ||
            !lv_obj_add_event_cb(env->tileview, home_scroll_frame, LV_EVENT_SCROLL_END, view)) {
        lv_obj_remove_event_cb_with_user_data(env->tileview, home_scroll_frame, view);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = create_activity_locked(view, layout->caption_y, layout->pad);
    if (err != ESP_OK) {
        lv_obj_remove_event_cb_with_user_data(env->tileview, home_scroll_frame, view);
        *view = (system_ui_home_scene_view_t) {
            0
        };
    }
    return err;
}

void system_ui_scene_view_set_hidden_locked(system_ui_home_scene_view_t *view, bool hidden)
{
    if (!view) {
        return;
    }
    view->card_hidden = hidden;
    system_ui_home_lobster_set_hidden_locked(view->lobster, hidden);
    if (view->caption) {
        lv_obj_set_flag(view->caption, LV_OBJ_FLAG_HIDDEN, hidden);
    }
}

bool system_ui_scene_view_has_character(const system_ui_home_scene_view_t *view)
{
    return view && view->lobster != NULL;
}

void system_ui_scene_view_style_caption_locked(system_ui_home_scene_view_t *view,
                                               uint32_t screen_h,
                                               const system_ui_home_layout_t *layout,
                                               const lv_font_t *font,
                                               lv_color_t color,
                                               bool scene)
{
    if (!view || !view->caption) {
        return;
    }
    int32_t line_h = lv_font_get_line_height(font);
    lv_obj_t *caption = view->caption;
    lv_obj_set_style_text_font(caption, font, 0);
    lv_obj_set_height(caption, line_h);
    lv_obj_set_style_text_color(caption, color, 0);
    // Keep the caption background transparent across all aspect ratios.
    lv_obj_set_style_pad_hor(caption, 0, 0);
    lv_obj_set_style_bg_opa(caption, LV_OPA_TRANSP, 0);
    int32_t y = scene ? system_ui_max_i32(layout->caption_y, (int32_t)screen_h - line_h - layout->pad / 2) : layout->caption_y;
    lv_obj_set_y(caption, y);
}

esp_err_t system_ui_scene_view_apply_locked(system_ui_home_scene_view_t *view,
                                            const system_ui_scene_view_env_t *env,
                                            const system_ui_home_layout_t *layout,
                                            system_ui_home_theme_t *theme,
                                            bool startup,
                                            esp_err_t *package_error,
                                            esp_err_t *theme_error)
{
    if (!view || !env || !layout || !theme) {
        return ESP_ERR_INVALID_ARG;
    }
    view->env = *env;
    esp_err_t err = ESP_OK;
    if (!system_ui_home_supports_scenes(env->screen_w, env->screen_h)) {
        theme->kind = SYSTEM_UI_HOME_THEME_CLOCK;
    }
    if (theme->kind == SYSTEM_UI_HOME_THEME_CLOCK) {
        system_ui_home_lobster_delete_locked(&view->lobster);
    } else {
        // Retry transient setup failures on a later switch without hiding supported themes.
        bool retry = !view->timer;
        if (retry) {
            err = startup ? ESP_ERR_NO_MEM : system_ui_scene_view_create_locked(view, env, layout);
        }
        if (err == ESP_OK) {
            err = system_ui_home_lobster_configure_locked(&view->lobster, env->home_tile,
                                                          env->screen_w, env->screen_h,
                                                          layout->content_top, layout->content_bottom,
                                                          layout->pad, theme, &view->playback);
        }
        if (err != ESP_OK && !startup) {
            if (retry) {
                system_ui_scene_view_delete_locked(view);
            }
            return err == ESP_ERR_NOT_SUPPORTED ? ESP_ERR_INVALID_SIZE : err;
        }
        if (err != ESP_OK && system_ui_home_theme_is_scene(theme)) {
            // Release the package cache before trying the smaller classic renderer.
            if (package_error) {
                *package_error = err;
            }
            system_ui_home_theme_release(theme);
            if (view->timer) {
                err = system_ui_home_lobster_configure_locked(&view->lobster, env->home_tile,
                                                              env->screen_w, env->screen_h,
                                                              layout->content_top, layout->content_bottom,
                                                              layout->pad, theme, &view->playback);
            }
        }
        if (err != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "Home scene unavailable: %s", esp_err_to_name(err));
        }
    }
    if (startup && theme_error) {
        // Rebuilding can recover the renderer but not a discarded package.
        esp_err_t pkg = package_error ? *package_error : ESP_OK;
        *theme_error = pkg != ESP_OK ? pkg : err;
    }
    set_animated_locked(view, view->lobster != NULL);
    return ESP_OK;
}
