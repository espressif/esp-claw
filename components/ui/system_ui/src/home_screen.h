/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "font_assets.h"
#include "home_network.h"
#include "home_theme.h"
#include "launcher.h"
#include "launcher_menu.h"
#include "lvgl.h"
#include "sdkconfig.h"
#include "system_ui_private.h"
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
#include "scene/home_activity.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*system_ui_home_next_theme_cb_t)(void *ctx);

typedef struct {
    const system_ui_fonts_t *fonts;
    system_ui_home_next_theme_cb_t on_next_theme;
    void *next_theme_ctx;
    system_ui_launcher_tap_cb_t on_launcher_tap;
    void *launcher_tap_ctx;
    system_ui_launcher_tap_cb_t on_launcher_remove;
    void *launcher_remove_ctx;
    system_ui_agent_activity_cb_t get_agent_activity;
    void *agent_activity_ctx;
} system_ui_home_hooks_t;

typedef struct {
    lv_obj_t *screen;
    lv_obj_t *wallpaper;
    lv_image_dsc_t wallpaper_dsc;
    lv_obj_t *tileview;
    // Horizontal drag samples belong to this tileview and run under the LVGL lock.
    uint32_t drag_tick;
    int32_t drag_x;
    int32_t drag_velocity;
    lv_obj_t *home_tile;
    lv_obj_t *content_host;
    lv_obj_t *status_label;
    lv_obj_t *time_label;
    lv_obj_t *date_label;
    lv_timer_t *clock_timer;
    system_ui_home_theme_t theme;
    esp_err_t package_error;
    _Atomic(esp_err_t) theme_error;
    system_ui_home_network_t network_view;
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_home_scene_view_t scene_view;
#endif
    system_ui_launcher_t launcher;
    system_ui_launcher_menu_t launcher_menu;
    system_ui_home_hooks_t hooks;
    system_ui_network_snapshot_t network;
    system_ui_language_t language;
    uint32_t width;
    uint32_t height;
    bool touch_available;
    bool active;
    char theme_cursor[SYSTEM_UI_THEME_ID_CAPACITY];
    uint8_t theme_notice_ticks;
} system_ui_home_t;

esp_err_t system_ui_home_create_locked(system_ui_home_t *home);
void system_ui_home_delete_locked(system_ui_home_t *home);
/* Free non-LVGL allocations after the owning display has already been torn down. */
void system_ui_home_release_detached(system_ui_home_t *home);
void system_ui_home_update_status_locked(system_ui_home_t *home);
void system_ui_home_sync_visibility_locked(system_ui_home_t *home);
void system_ui_home_set_network_locked(system_ui_home_t *home, const system_ui_network_snapshot_t *network);
void system_ui_home_set_network_card_open_locked(system_ui_home_t *home, bool open);
bool system_ui_home_is_network_card_open(const system_ui_home_t *home);
void system_ui_home_apply_language_locked(system_ui_home_t *home, system_ui_language_t language);
esp_err_t system_ui_home_commit_theme_locked(system_ui_home_t *home, system_ui_home_theme_t *next_theme);
esp_err_t system_ui_home_reload_locked(system_ui_home_t *home);
bool system_ui_home_can_cycle_theme_locked(const system_ui_home_t *home);
esp_err_t system_ui_home_theme_error(const system_ui_home_t *home);

#ifdef __cplusplus
}
#endif
