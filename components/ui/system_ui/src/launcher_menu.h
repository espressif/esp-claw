/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "font_assets.h"
#include "home_theme.h"
#include "launcher.h"
#include "lvgl.h"
#include "system_ui_private.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    lv_obj_t *scrim;
    lv_obj_t *card;
    lv_obj_t *title_label;
    lv_obj_t *info_btn;
    lv_obj_t *info_label;
    lv_obj_t *delete_btn;
    lv_obj_t *delete_label;
    lv_obj_t *info_body;
    lv_obj_t *close_btn;
    lv_obj_t *close_label;
    // Copied snapshot so the menu never retains a pointer into a reloaded launcher list.
    char app_id[SYSTEM_UI_LAUNCHER_ID_LEN];
    char title[SYSTEM_UI_LAUNCHER_TITLE_LEN];
    char action[SYSTEM_UI_PATH_MAX];
    char args_json[SYSTEM_UI_LAUNCHER_ARGS_LEN];
    bool removable;
    bool background;
    lv_area_t anchor_area;
    system_ui_palette_t palette;
    const system_ui_fonts_t *fonts;
    uint32_t screen_w;
    uint32_t screen_h;
    bool use_zh;
    bool confirm_delete;
    bool showing_info;
    system_ui_launcher_tap_cb_t on_remove;
    void *remove_ctx;
} system_ui_launcher_menu_t;

esp_err_t system_ui_launcher_menu_open_locked(system_ui_launcher_menu_t *menu,
                                              lv_obj_t *screen,
                                              const system_ui_launcher_app_t *app,
                                              const system_ui_palette_t *palette,
                                              const system_ui_fonts_t *fonts,
                                              uint32_t screen_w,
                                              uint32_t screen_h,
                                              bool use_zh,
                                              system_ui_launcher_tap_cb_t on_remove,
                                              void *remove_ctx);
void system_ui_launcher_menu_close_locked(system_ui_launcher_menu_t *menu);
bool system_ui_launcher_menu_is_open(const system_ui_launcher_menu_t *menu);
void system_ui_launcher_menu_set_language_locked(system_ui_launcher_menu_t *menu, bool use_zh);

#ifdef __cplusplus
}
#endif
