/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "launcher_menu.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "system_ui.h"

#define MENU_CARD_RADIUS 14
#define MENU_BTN_RADIUS 10
#define MENU_CARD_PAD_VER 8
#define MENU_CARD_PAD_HOR 10
#define MENU_CARD_PAD_ROW 6
#define MENU_BTN_PAD_VER 6
#define MENU_BTN_PAD_HOR 8
#define MENU_ANCHOR_GAP 6
#define MENU_MIN_CARD_WIDTH 184
#define MENU_MAX_CARD_WIDTH 240
#define MENU_MIN_MARGIN 12
#define MENU_MAX_MARGIN 32

#define MENU_COLOR_DELETE_BG 0x3b151a
#define MENU_COLOR_DELETE_BORDER 0xd94848
#define MENU_COLOR_DELETE_TEXT 0xff6b6b
#define MENU_COLOR_CONFIRM_BG 0xd9383a
#define MENU_COLOR_CONFIRM_TEXT 0xffffff

static const char *menu_text(bool use_zh, const char *zh, const char *en)
{
    return use_zh ? zh : en;
}

static void menu_reset_handles(system_ui_launcher_menu_t *menu)
{
    menu->title_label = NULL;
    menu->info_btn = NULL;
    menu->info_label = NULL;
    menu->delete_btn = NULL;
    menu->delete_label = NULL;
    menu->info_body = NULL;
    menu->close_btn = NULL;
    menu->close_label = NULL;
}

static void menu_format_info(const system_ui_launcher_menu_t *menu, char *buf, size_t size)
{
    const char *origin = menu->removable ? menu_text(menu->use_zh, "用户安装", "Installed") : menu_text(menu->use_zh, "系统内置", "Built-in");
    const char *mode = menu->background ? menu_text(menu->use_zh, "后台应用", "Background") : menu_text(menu->use_zh, "前台应用", "Foreground");
    if (menu->use_zh) {
        snprintf(buf, size, "ID: %s\n来源: %s\n模式: %s", menu->app_id, origin, mode);
    } else {
        snprintf(buf, size, "ID: %s\nType: %s\nMode: %s", menu->app_id, origin, mode);
    }
}

static void menu_compute_pos(const system_ui_launcher_menu_t *menu, int32_t card_w, int32_t card_h, int32_t *out_x, int32_t *out_y)
{
    int32_t short_side = system_ui_short_side_from(menu->screen_w, menu->screen_h);
    int32_t margin = system_ui_clamp_i32(short_side / 15, MENU_MIN_MARGIN, MENU_MAX_MARGIN);
    int32_t max_x = system_ui_max_i32(margin, (int32_t)menu->screen_w - margin - card_w);
    int32_t max_y = system_ui_max_i32(margin, (int32_t)menu->screen_h - margin - card_h);
    int32_t anchor_cx = (menu->anchor_area.x1 + menu->anchor_area.x2) / 2;
    int32_t x = system_ui_clamp_i32(anchor_cx - card_w / 2, margin, max_x);
    int32_t below_y = menu->anchor_area.y2 + MENU_ANCHOR_GAP;
    int32_t above_y = menu->anchor_area.y1 - MENU_ANCHOR_GAP - card_h;
    int32_t y;
    if (below_y <= max_y) {
        y = below_y;
    } else if (above_y >= margin) {
        y = above_y;
    } else {
        y = system_ui_clamp_i32(above_y, margin, max_y);
    }
    *out_x = x;
    *out_y = y;
}

static void menu_position_card_locked(system_ui_launcher_menu_t *menu)
{
    if (!menu->card) {
        return;
    }
    lv_obj_update_layout(menu->card);
    int32_t card_w = lv_obj_get_width(menu->card);
    int32_t card_h = lv_obj_get_height(menu->card);
    int32_t x = 0;
    int32_t y = 0;
    menu_compute_pos(menu, card_w, card_h, &x, &y);
    lv_obj_set_pos(menu->card, x, y);
}

static void menu_style_delete_btn(system_ui_launcher_menu_t *menu)
{
    if (!menu->delete_btn || !menu->delete_label) {
        return;
    }
    if (menu->confirm_delete) {
        lv_obj_set_style_bg_color(menu->delete_btn, system_ui_color(MENU_COLOR_CONFIRM_BG), 0);
        lv_obj_set_style_border_color(menu->delete_btn, system_ui_color(MENU_COLOR_CONFIRM_BG), 0);
        lv_obj_set_style_text_color(menu->delete_label, system_ui_color(MENU_COLOR_CONFIRM_TEXT), 0);
        lv_label_set_text(menu->delete_label, menu_text(menu->use_zh, "确认删除", "Confirm Delete"));
    } else {
        lv_obj_set_style_bg_color(menu->delete_btn, system_ui_color(MENU_COLOR_DELETE_BG), 0);
        lv_obj_set_style_border_color(menu->delete_btn, system_ui_color(MENU_COLOR_DELETE_BORDER), 0);
        lv_obj_set_style_text_color(menu->delete_label, system_ui_color(MENU_COLOR_DELETE_TEXT), 0);
        lv_label_set_text(menu->delete_label, menu_text(menu->use_zh, "删除", "Delete"));
    }
}

static lv_obj_t *menu_create_button(system_ui_launcher_menu_t *menu, const char *text, uint32_t bg, uint32_t border,
                                    uint32_t fg, lv_event_cb_t cb, lv_obj_t **out_label)
{
    lv_obj_t *btn = lv_button_create(menu->card);
    if (!btn) {
        return NULL;
    }
    lv_obj_set_width(btn, LV_PCT(100));
    lv_obj_set_height(btn, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(btn, system_ui_color(bg), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, system_ui_color(border), 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_radius(btn, MENU_BTN_RADIUS, 0);
    lv_obj_set_style_pad_ver(btn, MENU_BTN_PAD_VER, 0);
    lv_obj_set_style_pad_hor(btn, MENU_BTN_PAD_HOR, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *label = lv_label_create(btn);
    if (!label) {
        lv_obj_delete(btn);
        return NULL;
    }
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, system_ui_color(fg), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    system_ui_apply_launcher_font(menu->fonts, label);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(label);

    if (!lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, menu)) {
        lv_obj_delete(btn);
        return NULL;
    }
    *out_label = label;
    return btn;
}

static esp_err_t menu_populate_card_locked(system_ui_launcher_menu_t *menu);

static void menu_scrim_event_cb(lv_event_t *event)
{
    system_ui_launcher_menu_t *menu = lv_event_get_user_data(event);
    if (!menu || lv_event_get_target_obj(event) != menu->scrim) {
        return;
    }
    system_ui_launcher_menu_close_locked(menu);
}

static void menu_info_btn_event_cb(lv_event_t *event)
{
    system_ui_launcher_menu_t *menu = lv_event_get_user_data(event);
    if (!menu) {
        return;
    }
    system_ui_click_feedback();
    menu->showing_info = true;
    menu->confirm_delete = false;
    if (menu_populate_card_locked(menu) != ESP_OK) {
        system_ui_launcher_menu_close_locked(menu);
    }
}

static void menu_close_btn_event_cb(lv_event_t *event)
{
    system_ui_launcher_menu_t *menu = lv_event_get_user_data(event);
    if (!menu) {
        return;
    }
    system_ui_click_feedback();
    system_ui_launcher_menu_close_locked(menu);
}

static void menu_delete_btn_event_cb(lv_event_t *event)
{
    system_ui_launcher_menu_t *menu = lv_event_get_user_data(event);
    if (!menu || !menu->removable || !menu->on_remove) {
        return;
    }
    system_ui_click_feedback();
    if (!menu->confirm_delete) {
        menu->confirm_delete = true;
        menu_style_delete_btn(menu);
        return;
    }
    // Close and destroy the popup before invoking the removal callback.
    system_ui_launcher_app_t app_copy = {0};
    strlcpy(app_copy.id, menu->app_id, sizeof(app_copy.id));
    strlcpy(app_copy.title, menu->title, sizeof(app_copy.title));
    strlcpy(app_copy.action, menu->action, sizeof(app_copy.action));
    strlcpy(app_copy.args_json, menu->args_json, sizeof(app_copy.args_json));
    app_copy.removable = menu->removable;
    app_copy.background = menu->background;
    system_ui_launcher_tap_cb_t on_remove = menu->on_remove;
    void *remove_ctx = menu->remove_ctx;
    system_ui_launcher_menu_close_locked(menu);
    if (on_remove) {
        on_remove(&app_copy, remove_ctx);
    }
}

static esp_err_t menu_populate_card_locked(system_ui_launcher_menu_t *menu)
{
    lv_obj_clean(menu->card);
    menu_reset_handles(menu);

    lv_obj_t *title = lv_label_create(menu->card);
    ESP_RETURN_ON_FALSE(title != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher menu title failed");
    lv_label_set_text(title, menu->title);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, LV_PCT(100));
    lv_obj_set_style_text_color(title, system_ui_color(menu->palette.text), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_launcher_font(menu->fonts, title);
    lv_obj_remove_flag(title, LV_OBJ_FLAG_CLICKABLE);
    menu->title_label = title;

    if (menu->showing_info) {
        char info_buf[SYSTEM_UI_LAUNCHER_ID_LEN + 96];
        menu_format_info(menu, info_buf, sizeof(info_buf));
        lv_obj_t *body = lv_label_create(menu->card);
        ESP_RETURN_ON_FALSE(body != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher info body failed");
        lv_label_set_text(body, info_buf);
        lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(body, LV_PCT(100));
        lv_obj_set_style_text_color(body, system_ui_color(menu->palette.muted), 0);
        lv_obj_set_style_text_align(body, LV_TEXT_ALIGN_LEFT, 0);
        system_ui_apply_launcher_font(menu->fonts, body);
        lv_obj_remove_flag(body, LV_OBJ_FLAG_CLICKABLE);
        menu->info_body = body;

        menu->close_btn = menu_create_button(menu, menu_text(menu->use_zh, "关闭", "Close"),
                                             menu->palette.backdrop, menu->palette.border, menu->palette.text,
                                             menu_close_btn_event_cb, &menu->close_label);
        ESP_RETURN_ON_FALSE(menu->close_btn != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher close button failed");
    } else {
        menu->info_btn = menu_create_button(menu, menu_text(menu->use_zh, "应用信息", "App Info"),
                                            menu->palette.backdrop, menu->palette.border, menu->palette.text,
                                            menu_info_btn_event_cb, &menu->info_label);
        ESP_RETURN_ON_FALSE(menu->info_btn != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher info button failed");

        if (menu->removable && menu->on_remove != NULL) {
            menu->delete_btn = menu_create_button(menu, menu_text(menu->use_zh, "删除", "Delete"),
                                                  MENU_COLOR_DELETE_BG, MENU_COLOR_DELETE_BORDER, MENU_COLOR_DELETE_TEXT,
                                                  menu_delete_btn_event_cb, &menu->delete_label);
            ESP_RETURN_ON_FALSE(menu->delete_btn != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher delete button failed");
            menu_style_delete_btn(menu);
        }
    }

    menu_position_card_locked(menu);
    return ESP_OK;
}

esp_err_t system_ui_launcher_menu_open_locked(system_ui_launcher_menu_t *menu,
                                              lv_obj_t *screen,
                                              const system_ui_launcher_app_t *app,
                                              const system_ui_palette_t *palette,
                                              const system_ui_fonts_t *fonts,
                                              uint32_t screen_w,
                                              uint32_t screen_h,
                                              bool use_zh,
                                              system_ui_launcher_tap_cb_t on_remove,
                                              void *remove_ctx)
{
    ESP_RETURN_ON_FALSE(menu && screen && app && app->card && palette && screen_w > 0 && screen_h > 0,
                        ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid launcher menu args");
    system_ui_launcher_menu_close_locked(menu);

    strlcpy(menu->app_id, app->id, sizeof(menu->app_id));
    strlcpy(menu->title, app->title, sizeof(menu->title));
    strlcpy(menu->action, app->action, sizeof(menu->action));
    strlcpy(menu->args_json, app->args_json, sizeof(menu->args_json));
    menu->removable = app->removable;
    menu->background = app->background;
    lv_obj_get_coords(app->card, &menu->anchor_area);
    menu->palette = *palette;
    menu->fonts = fonts;
    menu->screen_w = screen_w;
    menu->screen_h = screen_h;
    menu->use_zh = use_zh;
    menu->confirm_delete = false;
    menu->showing_info = false;
    menu->on_remove = on_remove;
    menu->remove_ctx = remove_ctx;

    lv_obj_t *scrim = lv_obj_create(screen);
    if (!scrim) {
        system_ui_launcher_menu_close_locked(menu);
        return ESP_ERR_NO_MEM;
    }
    lv_obj_set_pos(scrim, 0, 0);
    lv_obj_set_size(scrim, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(scrim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_50, 0);
    lv_obj_set_style_border_width(scrim, 0, 0);
    lv_obj_set_style_radius(scrim, 0, 0);
    lv_obj_set_style_pad_all(scrim, 0, 0);
    lv_obj_clear_flag(scrim, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scrim, LV_OBJ_FLAG_CLICKABLE);
    menu->scrim = scrim;

    if (!lv_obj_add_event_cb(scrim, menu_scrim_event_cb, LV_EVENT_CLICKED, menu)) {
        system_ui_launcher_menu_close_locked(menu);
        return ESP_ERR_NO_MEM;
    }

    int32_t short_side = system_ui_short_side_from(screen_w, screen_h);
    int32_t margin = system_ui_clamp_i32(short_side / 15, MENU_MIN_MARGIN, MENU_MAX_MARGIN);
    int32_t card_w = system_ui_min_i32(system_ui_clamp_i32(short_side * 65 / 100, MENU_MIN_CARD_WIDTH, MENU_MAX_CARD_WIDTH),
                                       (int32_t)screen_w - 2 * margin);
    lv_obj_t *card = lv_obj_create(scrim);
    if (!card) {
        system_ui_launcher_menu_close_locked(menu);
        return ESP_ERR_NO_MEM;
    }
    lv_obj_set_width(card, card_w);
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(card, system_ui_color(palette->surface), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(card, system_ui_color(palette->border), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, MENU_CARD_RADIUS, 0);
    lv_obj_set_style_pad_ver(card, MENU_CARD_PAD_VER, 0);
    lv_obj_set_style_pad_hor(card, MENU_CARD_PAD_HOR, 0);
    lv_obj_set_style_pad_row(card, MENU_CARD_PAD_ROW, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    // Keep taps on card padding from bubbling to the scrim and dismissing the menu.
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    menu->card = card;

    esp_err_t err = menu_populate_card_locked(menu);
    if (err != ESP_OK) {
        system_ui_launcher_menu_close_locked(menu);
        return err;
    }
    return ESP_OK;
}

void system_ui_launcher_menu_close_locked(system_ui_launcher_menu_t *menu)
{
    if (!menu) {
        return;
    }
    if (menu->scrim) {
        lv_obj_delete(menu->scrim);
        menu->scrim = NULL;
    }
    memset(menu, 0, sizeof(*menu));
}

bool system_ui_launcher_menu_is_open(const system_ui_launcher_menu_t *menu)
{
    return menu && menu->scrim != NULL;
}

void system_ui_launcher_menu_set_language_locked(system_ui_launcher_menu_t *menu, bool use_zh)
{
    if (!menu) {
        return;
    }
    menu->use_zh = use_zh;
    if (!menu->scrim || !menu->card) {
        return;
    }
    if (menu->info_label) {
        lv_label_set_text(menu->info_label, menu_text(use_zh, "应用信息", "App Info"));
    }
    if (menu->delete_label) {
        menu_style_delete_btn(menu);
    }
    if (menu->info_body) {
        char info_buf[SYSTEM_UI_LAUNCHER_ID_LEN + 96];
        menu_format_info(menu, info_buf, sizeof(info_buf));
        lv_label_set_text(menu->info_body, info_buf);
    }
    if (menu->close_label) {
        lv_label_set_text(menu->close_label, menu_text(use_zh, "关闭", "Close"));
    }
    menu_position_card_locked(menu);
}
