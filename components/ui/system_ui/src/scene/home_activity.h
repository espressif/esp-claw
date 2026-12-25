/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "home_theme.h"
#include "lobster/home_lobster.h"
#include "lobster/lobster_playback.h"
#include "lvgl.h"
#include "system_ui_private.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    lv_obj_t *home_tile;
    lv_obj_t *tileview;
    uint32_t screen_w;
    uint32_t screen_h;
    const lv_font_t *font;
    system_ui_agent_activity_cb_t get_agent_activity;
    void *agent_activity_ctx;
    bool (*is_home_visible)(void *ctx);
    bool (*use_zh)(void *ctx);
    void *host_ctx;
} system_ui_scene_view_env_t;

typedef struct {
    lv_obj_t *caption;
    lv_timer_t *timer;
    lobster_playback_t playback;
    size_t caption_subagents;
    system_ui_home_lobster_handle_t lobster;
    system_ui_scene_view_env_t env;
    bool card_hidden;
} system_ui_home_scene_view_t;

esp_err_t system_ui_scene_view_create_locked(system_ui_home_scene_view_t *view,
                                             const system_ui_scene_view_env_t *env,
                                             const system_ui_home_layout_t *layout);
esp_err_t system_ui_scene_view_apply_locked(system_ui_home_scene_view_t *view,
                                            const system_ui_scene_view_env_t *env,
                                            const system_ui_home_layout_t *layout,
                                            system_ui_home_theme_t *theme,
                                            bool startup,
                                            esp_err_t *package_error,
                                            esp_err_t *theme_error);
void system_ui_scene_view_style_caption_locked(system_ui_home_scene_view_t *view,
                                               uint32_t screen_h,
                                               const system_ui_home_layout_t *layout,
                                               const lv_font_t *font,
                                               lv_color_t color,
                                               bool scene);
void system_ui_scene_view_set_visible_locked(system_ui_home_scene_view_t *view, bool visible);
void system_ui_scene_view_set_hidden_locked(system_ui_home_scene_view_t *view, bool hidden);
void system_ui_scene_view_refresh_language_locked(system_ui_home_scene_view_t *view, bool use_zh);
bool system_ui_scene_view_has_character(const system_ui_home_scene_view_t *view);
void system_ui_scene_view_delete_locked(system_ui_home_scene_view_t *view);

#ifdef __cplusplus
}
#endif
