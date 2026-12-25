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
#include "font_assets.h"
#include "home_theme.h"
#include "lvgl.h"
#include "sdkconfig.h"
#include "system_ui_private.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct system_ui_launcher_app_t {
    char id[SYSTEM_UI_LAUNCHER_ID_LEN];
    char title[SYSTEM_UI_LAUNCHER_TITLE_LEN];
    char action[SYSTEM_UI_PATH_MAX];
    char icon_path[SYSTEM_UI_PATH_MAX];
    char args_json[SYSTEM_UI_LAUNCHER_ARGS_LEN];
    lv_obj_t *card;
    lv_obj_t *icon_box;
    lv_obj_t *placeholder_label;
    lv_obj_t *title_label;
    lv_image_dsc_t icon_dsc;
    uint8_t *icon_data;
    size_t icon_data_size;
    uint16_t icon_side;
    uint16_t icon_radius;
    int order;
    bool removable;
    bool background;
    struct system_ui_launcher_app_t *next;
} system_ui_launcher_app_t;

typedef struct {
    lv_obj_t *tile;
    lv_obj_t *decor_image;
    lv_obj_t *page_label;
} system_ui_launcher_page_t;

typedef struct {
    uint8_t rows;
    uint8_t cols;
} system_ui_launcher_layout_t;

typedef void (*system_ui_launcher_tap_cb_t)(const system_ui_launcher_app_t *app, void *ctx);
typedef void (*system_ui_launcher_long_press_cb_t)(const system_ui_launcher_app_t *app, void *ctx);

typedef struct {
    system_ui_launcher_tap_cb_t on_tap;
    void *tap_ctx;
    system_ui_launcher_long_press_cb_t on_long_press;
    void *long_press_ctx;
} system_ui_launcher_callbacks_t;

typedef struct {
    system_ui_launcher_layout_t layout;
    system_ui_launcher_app_t *apps;
    size_t app_count;
    system_ui_launcher_page_t *pages;
    size_t page_count;
    lv_obj_t *tileview;
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    lv_image_dsc_t header_dsc;
#endif
    system_ui_launcher_tap_cb_t on_tap;
    void *tap_ctx;
    system_ui_launcher_long_press_cb_t on_long_press;
    void *long_press_ctx;
} system_ui_launcher_t;

esp_err_t system_ui_launcher_load_locked(system_ui_launcher_t *launcher,
                                         uint32_t width,
                                         uint32_t height,
                                         const system_ui_fonts_t *fonts);
esp_err_t system_ui_launcher_create_pages_locked(system_ui_launcher_t *launcher,
                                                 lv_obj_t *tileview,
                                                 uint32_t width,
                                                 uint32_t height,
                                                 const system_ui_fonts_t *fonts,
                                                 const system_ui_home_theme_t *theme,
                                                 const system_ui_launcher_callbacks_t *callbacks);
void system_ui_launcher_apply_theme_locked(system_ui_launcher_t *launcher,
                                           uint32_t width,
                                           uint32_t height,
                                           const system_ui_fonts_t *fonts,
                                           const system_ui_home_theme_t *theme);
/* Caller must delete the owning tileview/screen before calling load_locked or destroy_pages_locked. */
void system_ui_launcher_destroy_pages_locked(system_ui_launcher_t *launcher);
/* Free non-LVGL allocations after the owning display has already been torn down. */
void system_ui_launcher_release_detached(system_ui_launcher_t *launcher);
size_t system_ui_launcher_app_count(const system_ui_launcher_t *launcher);
lv_obj_t *system_ui_launcher_first_tile(const system_ui_launcher_t *launcher);

#ifdef __cplusplus
}
#endif
