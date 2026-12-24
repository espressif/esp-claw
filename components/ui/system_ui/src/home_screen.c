/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "display_service.h"
#include "esp_check.h"
#include "esp_log.h"

#define SYSTEM_UI_HOME_CLOCK_CENTER_PCT 45
#define SYSTEM_UI_HOME_DATE_Y_PCT 56
#define SYSTEM_UI_HOME_COMPACT_TIME_WIDTH 104
#define SYSTEM_UI_HOME_COMPACT_DATE_WIDTH 168
#define SYSTEM_UI_HOME_COMPACT_CLOCK_HEIGHT 34
#define SYSTEM_UI_HOME_INLINE_TIME_MIN_WIDTH 240
#define SYSTEM_UI_HOME_INLINE_TIME_MAX_HEIGHT 320
#define SYSTEM_UI_HOME_CLOCK_CHECK_MS 1000
#define SYSTEM_UI_THEME_NOTICE_TICKS 2
#define SYSTEM_UI_HOME_CAPTION_INSET_PCT 12

struct system_ui_theme_change {
    system_ui_home_theme_t theme;
    uint32_t generation;
};

static system_ui_home_layout_t system_ui_home_layout(void)
{
    int32_t width = (int32_t)s_ui.width;
    int32_t height = (int32_t)s_ui.height;
    int32_t short_side = system_ui_short_side_from(s_ui.width, s_ui.height);
    int32_t pad = system_ui_clamp_i32(short_side / 16, 14, 30);
    int32_t line_h = lv_font_get_line_height(s_ui.font ? s_ui.font : lv_font_get_default());
    int32_t header_y = system_ui_clamp_i32(height / 22, 10, 40);
    int32_t status_h = system_ui_max_i32(line_h, system_ui_clamp_i32(short_side / 9, 28, 42));
    bool inline_time = width >= SYSTEM_UI_HOME_INLINE_TIME_MIN_WIDTH && height < SYSTEM_UI_HOME_INLINE_TIME_MAX_HEIGHT;
    int32_t compact_y = header_y - 2 + (inline_time ? 0 : status_h);
    int32_t compact_h = inline_time ? status_h : system_ui_max_i32(SYSTEM_UI_HOME_COMPACT_CLOCK_HEIGHT, line_h);
    int32_t caption_y = height - system_ui_max_i32(line_h + pad / 2, height * SYSTEM_UI_HOME_CAPTION_INSET_PCT / 100);
    int32_t clock_h = system_ui_clamp_i32(height * 30 / 100, 68, 118);
    int32_t clock_w = system_ui_clamp_i32(width - system_ui_clamp_i32(short_side / 8, 28, 64), 176, 380);
    int32_t clock_center_y = system_ui_clamp_i32(height * SYSTEM_UI_HOME_CLOCK_CENTER_PCT / 100, clock_h / 2 + 64, height - 48);
    int32_t date_y = system_ui_clamp_i32(height * SYSTEM_UI_HOME_DATE_Y_PCT / 100, clock_center_y + clock_h / 2 + 4, height - 42);

    return (system_ui_home_layout_t) {
        .pad = pad,
        .header_y = header_y,
        .status_h = status_h,
        .clock_y = clock_center_y - clock_h / 2,
        .clock_w = clock_w,
        .clock_h = clock_h,
        .date_y = date_y,
        .line_h = line_h,
        .inline_time = inline_time,
        .compact_y = compact_y,
        .compact_h = compact_h,
        .content_top = compact_y + compact_h + pad / 3,
        .content_bottom = caption_y - system_ui_clamp_i32(short_side / 30, 4, 16),
        .caption_y = caption_y,
    };
}

static void system_ui_home_set_text_locked(lv_obj_t *label, const char *text)
{
    if (!label) {
        return;
    }
    const char *current = lv_label_get_text(label);
    if (!current || strcmp(current, text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void system_ui_home_update_clock_locked(void)
{
    time_t now = time(NULL);
    struct tm tm_now = {0};
    char time_text[16];
    char date_text[32];

    if (now > 0 && localtime_r(&now, &tm_now)) {
        strftime(time_text, sizeof(time_text), "%H:%M", &tm_now);
        strftime(date_text, sizeof(date_text), "%a, %d %b", &tm_now);
    } else {
        snprintf(time_text, sizeof(time_text), "--:--");
        snprintf(date_text, sizeof(date_text), "---  --.--");
    }

    system_ui_home_set_text_locked(s_ui.time_label, time_text);
    system_ui_home_set_text_locked(s_ui.date_label, date_text);
}

static void system_ui_home_set_visible_locked(bool visible)
{
    if (visible) {
        system_ui_home_update_clock_locked();
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_home_activity_set_visible_locked(visible);
#endif
}

void system_ui_home_sync_visibility_locked(void)
{
    bool visible = s_ui.started && s_ui.home_clock_timer && s_ui.home_screen == lv_screen_active() &&
                   lv_tileview_get_tile_active(s_ui.tileview) == s_ui.home_tile &&
                   !display_service_has_exclusive_session();
    system_ui_home_set_visible_locked(visible);
}

static void system_ui_home_clock_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_ui.theme_notice_ticks && --s_ui.theme_notice_ticks == 0) {
        system_ui_home_update_locked();
    }
    // A display observer can time out. Recover on the existing 1 Hz tick without drawing hidden UI.
    system_ui_home_sync_visibility_locked();
}

static void system_ui_home_visibility_event(lv_event_t *event)
{
    // The outgoing screen can still be active at unload start.
    if (lv_event_get_code(event) == LV_EVENT_SCREEN_UNLOAD_START) {
        system_ui_home_set_visible_locked(false);
    } else {
        system_ui_home_sync_visibility_locked();
    }
}

static void home_scroll_begin(lv_event_t *event)
{
    // The first snap update would otherwise repeat the last drag position for a refresh period.
    lv_anim_t *snap = lv_event_get_param(event);
    if (snap && snap->act_time == 0 && lv_indev_active()) {
        snap->act_time = LV_DEF_REFR_PERIOD;
    }
}

void system_ui_home_update_locked(void)
{
    if (s_ui.theme_notice_ticks) {
        system_ui_home_set_text_locked(s_ui.status_label, system_ui_home_theme_info(&s_ui.home_theme)->name);
        return;
    }
    char status[96];
    if (s_ui.network.sta_connected && s_ui.network.ap_ssid[0]) {
        snprintf(status, sizeof(status), "WIFI ON  |  AP %s", s_ui.network.ap_ssid);
    } else if (s_ui.network.sta_connected) {
        snprintf(status, sizeof(status), "WIFI ON");
    } else if (s_ui.network.ap_ssid[0]) {
        snprintf(status, sizeof(status), "WIFI OFF  |  AP %s", s_ui.network.ap_ssid);
    } else {
        snprintf(status, sizeof(status), "WIFI OFF");
    }

    if (s_ui.status_label) {
        // Keep scrolling unless the user can tap through to the full AP name.
        bool has_ap_card = s_ui.touch_available && s_ui.home_network.content && !s_ui.network.sta_connected &&
                           system_ui_has_ipv4_address(s_ui.network.ap_ip);
        lv_label_long_mode_t mode = has_ap_card ? LV_LABEL_LONG_DOT : LV_LABEL_LONG_SCROLL_CIRCULAR;
        if (lv_label_get_long_mode(s_ui.status_label) != mode) {
            lv_label_set_long_mode(s_ui.status_label, mode);
        }
        system_ui_home_set_text_locked(s_ui.status_label, status);
    }
}

static esp_err_t system_ui_home_create_status_bar_locked(const system_ui_home_layout_t *layout)
{
    lv_obj_t *bar = lv_obj_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(bar != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create status bar failed");
    lv_obj_set_height(bar, layout->status_h);
    lv_obj_align(bar, LV_ALIGN_TOP_LEFT, layout->pad, layout->header_y - 2);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    /* Keep network state centered at the top as one compact status group. */
    s_ui.status_label = lv_label_create(bar);
    ESP_RETURN_ON_FALSE(s_ui.status_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create status failed");
    lv_obj_set_height(s_ui.status_label, layout->status_h);
    lv_obj_set_style_text_color(s_ui.status_label, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(s_ui.status_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_ui.status_label);

    return ESP_OK;
}

void system_ui_home_content_sync_locked(void)
{
    bool card = s_ui.home_network.qr != NULL;
    bool compact = false;
    if (card) {
        lv_color_t tint = lv_obj_get_style_bg_color(s_ui.home_screen, LV_PART_MAIN);
        lv_obj_set_style_bg_color(s_ui.home_network.name, tint, 0);
        lv_obj_set_style_bg_color(s_ui.home_network.address, tint, 0);
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    compact = system_ui_scene_set_hidden_locked(card);
#endif
    // The compact header remains above the network card.
    lv_obj_set_flag(s_ui.time_label, LV_OBJ_FLAG_HIDDEN, card && !compact);
    if (!compact) {
        lv_obj_set_flag(s_ui.date_label, LV_OBJ_FLAG_HIDDEN, card);
    }
    system_ui_home_sync_visibility_locked();
}

static void create_home_content_locked(const system_ui_home_layout_t *layout)
{
    if (system_ui_short_side_from(s_ui.width, s_ui.height) < SYSTEM_UI_HOME_MIN_PANEL_SIDE) {
        return;
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    if (system_ui_scene_create_locked(layout) != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "Home activity unavailable");
    }
#endif
#if LV_USE_QRCODE
    if (system_ui_home_network_create_locked(layout->content_top, layout->caption_y + layout->line_h, layout->pad) != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "Home network card unavailable");
    }
#endif
}

static esp_err_t apply_home_layout_locked(const system_ui_home_layout_t *layout, system_ui_home_theme_t *theme, bool startup)
{
    bool compact = false;
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    esp_err_t err = system_ui_scene_apply_locked(layout, theme, startup);
    if (err != ESP_OK) {
        return err;
    }
    compact = s_ui.home_lobster != NULL;
#else
    if (startup) {
        s_ui.home_theme_error = s_ui.home_package_error;
    }
#endif
    theme->clock_fallback = !compact && !theme->clock;
    bool scene = compact && theme->background;
    bool small = scene && system_ui_short_side_from(s_ui.width, s_ui.height) < SYSTEM_UI_HOME_SMALL_TEXT_THRESHOLD;
    const lv_font_t *font = small && s_ui.launcher_font ? s_ui.launcher_font : s_ui.font;
    font = font ? font : lv_font_get_default();
    int32_t line_h = lv_font_get_line_height(font);
    int32_t content_w = (int32_t)s_ui.width - layout->pad * 2;
    int32_t time_w = system_ui_min_i32(content_w, small ? line_h * 5 / 2 : SYSTEM_UI_HOME_COMPACT_TIME_WIDTH);
    int32_t date_w = small ? line_h * 5 : SYSTEM_UI_HOME_COMPACT_DATE_WIDTH;
    int32_t status_w = content_w - (compact && layout->inline_time ? time_w : 0);
    lv_obj_set_width(lv_obj_get_parent(s_ui.status_label), status_w);
    lv_obj_set_size(s_ui.status_label, status_w, line_h);
    lv_obj_set_style_text_font(s_ui.status_label, font, 0);
    lv_obj_set_style_text_font(s_ui.date_label, font, 0);
    lv_color_t backdrop = compact ? lv_color_black() : system_ui_color(SYSTEM_UI_COLOR_BG);
    lv_obj_set_style_bg_color(s_ui.home_screen, scene ? system_ui_color(theme->backdrop) : backdrop, 0);
    lv_color_t muted = system_ui_color(scene ? theme->muted : SYSTEM_UI_COLOR_MUTED);
    lv_color_t text = system_ui_color(scene ? theme->text : SYSTEM_UI_COLOR_TEXT);
    lv_obj_set_style_text_color(s_ui.status_label, muted, 0);
    lv_obj_set_style_text_color(s_ui.date_label, muted, 0);
    lv_obj_set_style_text_color(s_ui.time_label, text, 0);
    if (s_ui.home_network.qr) {
        lv_obj_set_style_text_color(s_ui.home_network.name, text, 0);
        lv_obj_set_style_text_color(s_ui.home_network.address, muted, 0);
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_style_caption_locked(layout, font, scene ? text : muted, scene);
#endif

    if (compact) {
        bool date = !layout->inline_time && content_w >= time_w + date_w;
        int32_t y = layout->compact_y + (layout->compact_h - line_h) / 2;
        lv_obj_set_size(s_ui.time_label, time_w, line_h);
        lv_obj_set_style_text_font(s_ui.time_label, font, 0);
        if (layout->inline_time) {
            lv_obj_align(s_ui.time_label, LV_ALIGN_TOP_RIGHT, -layout->pad, y);
        } else {
            lv_obj_align(s_ui.time_label, LV_ALIGN_TOP_MID, date ? -date_w / 2 : 0, y);
        }
        lv_obj_set_width(s_ui.date_label, date_w);
        lv_obj_align(s_ui.date_label, LV_ALIGN_TOP_MID, time_w / 2, y);
        lv_obj_set_flag(s_ui.date_label, LV_OBJ_FLAG_HIDDEN, !date);
    } else {
        lv_obj_set_size(s_ui.time_label, layout->clock_w, layout->clock_h);
        system_ui_apply_clock_font(s_ui.time_label);
        lv_obj_align(s_ui.time_label, LV_ALIGN_TOP_MID, 0, layout->clock_y);
        lv_obj_set_width(s_ui.date_label, layout->clock_w);
        lv_obj_align(s_ui.date_label, LV_ALIGN_TOP_MID, 0, layout->date_y);
    }
    system_ui_home_content_sync_locked();
    return ESP_OK;
}

esp_err_t system_ui_home_theme_status(void)
{
    return s_ui.home_theme_error;
}

esp_err_t system_ui_current_theme(system_ui_theme_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (s_ui.started && s_ui.home_clock_timer) {
        *out = *system_ui_home_theme_info(&s_ui.home_theme);
    } else {
        err = ESP_ERR_INVALID_STATE;
    }
    system_ui_unlock();
    return err;
}

static bool theme_change_allowed_locked(void)
{
    return s_ui.started && !s_ui.event_task_stop && s_ui.home_clock_timer && !display_service_has_exclusive_session();
}

esp_err_t system_ui_prepare_home_theme(const char *theme_id, system_ui_theme_change_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    if (!theme_change_allowed_locked()) {
        system_ui_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t generation = s_ui.generation;
    uint32_t width = s_ui.width;
    uint32_t height = s_ui.height;
    system_ui_unlock();

    system_ui_theme_change_handle_t change = calloc(1, sizeof(*change));
    if (!change) {
        return ESP_ERR_NO_MEM;
    }
    change->generation = generation;
    err = system_ui_home_theme_load(theme_id, width, height, &change->theme);
    if (err != ESP_OK) {
        free(change);
        change = NULL;
        return err;
    }
    *out = change;
    return ESP_OK;
}

void system_ui_apply_language_locked(system_ui_language_t language)
{
    if (s_ui.language == language) {
        return;
    }
    s_ui.language = language;
    system_ui_home_update_locked();
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_home_activity_refresh_language_locked();
#endif
#if LV_USE_QRCODE
    system_ui_home_network_update_locked();
#endif
}

esp_err_t system_ui_home_commit_theme_locked(system_ui_theme_change_handle_t change)
{
    if (!theme_change_allowed_locked() || change->generation != s_ui.generation) {
        return ESP_ERR_INVALID_STATE;
    }
    system_ui_home_layout_t layout = system_ui_home_layout();
    esp_err_t err = apply_home_layout_locked(&layout, &change->theme, false);
    if (err != ESP_OK) {
        return err;
    }
    system_ui_home_theme_t previous = s_ui.home_theme;
    s_ui.home_theme = change->theme;
    change->theme = previous;
    s_ui.home_package_error = ESP_OK;
    s_ui.home_theme_error = ESP_OK;
    system_ui_launcher_apply_theme_locked();
    s_ui.theme_cursor[0] = '\0';
    s_ui.theme_notice_ticks = SYSTEM_UI_THEME_NOTICE_TICKS;
    system_ui_home_update_locked();
    return ESP_OK;
}

esp_err_t system_ui_finish_home_theme(system_ui_theme_change_handle_t change, bool apply)
{
    if (!change) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    if (apply) {
        err = system_ui_lock();
        if (err == ESP_OK) {
            err = system_ui_home_commit_theme_locked(change);
            system_ui_unlock();
        }
    }
    system_ui_home_theme_release(&change->theme);
    free(change);
    change = NULL;
    return err;
}

esp_err_t system_ui_set_home_theme(const char *theme_id)
{
    system_ui_theme_change_handle_t change = NULL;
    esp_err_t err = system_ui_prepare_home_theme(theme_id, &change);
    return err == ESP_OK ? system_ui_finish_home_theme(change, true) : err;
}

static esp_err_t system_ui_create_home_tile_locked(void)
{
    system_ui_home_layout_t layout = system_ui_home_layout();
    lv_dir_t dir = s_ui.launcher_app_count > 0 ? LV_DIR_RIGHT : LV_DIR_NONE;

    /* The home page is the first tile; launcher pages, when present, sit to the right. */
    s_ui.home_tile = lv_tileview_add_tile(s_ui.tileview, 0, 0, dir);
    ESP_RETURN_ON_FALSE(s_ui.home_tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home tile failed");
    // Keep the shared wallpaper visible; the QR code supplies its own white quiet zone.
    lv_obj_set_style_bg_opa(s_ui.home_tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.home_tile, 0, 0);
    lv_obj_set_style_pad_all(s_ui.home_tile, 0, 0);
    lv_obj_clear_flag(s_ui.home_tile, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(s_ui.home_tile);

    create_home_content_locked(&layout);
    ESP_RETURN_ON_ERROR(system_ui_home_create_status_bar_locked(&layout), SYSTEM_UI_TAG, "create status bar failed");

    s_ui.time_label = lv_label_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(s_ui.time_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create time failed");
    lv_label_set_long_mode(s_ui.time_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(s_ui.time_label, LV_TEXT_ALIGN_CENTER, 0);

    s_ui.date_label = lv_label_create(s_ui.home_tile);
    ESP_RETURN_ON_FALSE(s_ui.date_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create date failed");
    lv_obj_set_style_text_align(s_ui.date_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(s_ui.date_label);
    ESP_RETURN_ON_ERROR(apply_home_layout_locked(&layout, &s_ui.home_theme, true), SYSTEM_UI_TAG, "apply home layout failed");

    s_ui.home_clock_timer = lv_timer_create(system_ui_home_clock_timer_cb, SYSTEM_UI_HOME_CLOCK_CHECK_MS, NULL);
    ESP_RETURN_ON_FALSE(s_ui.home_clock_timer != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home clock timer failed");
    system_ui_home_update_locked();
    system_ui_home_update_clock_locked();
    return ESP_OK;
}

static esp_err_t create_home_screen_locked(void)
{
    s_ui.home_screen = lv_obj_create(NULL);
    ESP_RETURN_ON_FALSE(s_ui.home_screen != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home failed");
    lv_obj_set_style_bg_color(s_ui.home_screen, system_ui_color(SYSTEM_UI_COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_ui.home_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_ui.home_screen, 0, 0);
    lv_obj_set_style_pad_all(s_ui.home_screen, 0, 0);
    lv_obj_clear_flag(s_ui.home_screen, LV_OBJ_FLAG_SCROLLABLE);

    s_ui.tileview = lv_tileview_create(s_ui.home_screen);
    ESP_RETURN_ON_FALSE(s_ui.tileview != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create tileview failed");
    lv_obj_set_size(s_ui.tileview, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(s_ui.tileview, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ui.tileview, 0, 0);
    lv_obj_set_style_pad_all(s_ui.tileview, 0, 0);
    lv_obj_set_scrollbar_mode(s_ui.tileview, LV_SCROLLBAR_MODE_OFF);
    // Invisible scrollbar state transitions can invalidate the entire viewport on release.
    lv_obj_remove_style(s_ui.tileview, NULL, LV_PART_SCROLLBAR | LV_STATE_ANY);
    ESP_RETURN_ON_FALSE(lv_obj_add_event_cb(s_ui.tileview, home_scroll_begin, LV_EVENT_SCROLL_BEGIN, NULL),
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "register desktop snap failed");

    ESP_RETURN_ON_ERROR(system_ui_create_home_tile_locked(), SYSTEM_UI_TAG, "create home tile failed");
    ESP_RETURN_ON_ERROR(system_ui_launcher_create_pages_locked(), SYSTEM_UI_TAG, "create launcher pages failed");
    ESP_RETURN_ON_FALSE(lv_obj_add_event_cb(s_ui.home_screen, system_ui_home_visibility_event, LV_EVENT_SCREEN_UNLOAD_START, NULL) &&
                        lv_obj_add_event_cb(s_ui.home_screen, system_ui_home_visibility_event, LV_EVENT_SCREEN_LOADED, NULL) &&
                        lv_obj_add_event_cb(s_ui.tileview, system_ui_home_visibility_event, LV_EVENT_VALUE_CHANGED, NULL),
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "register home visibility events failed");
    lv_tileview_set_tile(s_ui.tileview, s_ui.home_tile, LV_ANIM_OFF);
    system_ui_load_screen_locked(s_ui.home_screen);
    return ESP_OK;
}

esp_err_t system_ui_create_home_locked(void)
{
    ESP_RETURN_ON_ERROR(system_ui_launcher_load_locked(), SYSTEM_UI_TAG, "load launcher failed");
    return create_home_screen_locked();
}

esp_err_t system_ui_set_network_card_open(bool open)
{
#if LV_USE_QRCODE
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    esp_err_t err = s_ui.started ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        if (open) {
            system_ui_home_network_open_locked();
        } else {
            system_ui_home_network_close_locked();
        }
    }
    system_ui_unlock();
    return err;
#else
    (void)open;
    return ESP_OK;
#endif
}

esp_err_t system_ui_set_language(system_ui_language_t language)
{
    if (language != SYSTEM_UI_LANGUAGE_EN && language != SYSTEM_UI_LANGUAGE_ZH_CN) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    esp_err_t err = s_ui.started ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        system_ui_apply_language_locked(language);
    }
    system_ui_unlock();
    return err;
}

esp_err_t system_ui_show_home(void)
{
    ESP_RETURN_ON_FALSE(s_ui.started && s_ui.home_screen, ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_FALSE(!display_service_has_exclusive_session(), ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "exclusive display session active");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (s_ui.tileview && s_ui.home_tile) {
        lv_tileview_set_tile(s_ui.tileview, s_ui.home_tile, LV_ANIM_OFF);
    }
    system_ui_load_screen_locked(s_ui.home_screen);
    system_ui_home_sync_visibility_locked();
    system_ui_unlock();
    return ESP_OK;
}

esp_err_t system_ui_reload_home(void)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE,
                        SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_ERROR(system_ui_lock(), SYSTEM_UI_TAG, "lock failed");
    if (!s_ui.started) {
        system_ui_unlock();
        ESP_LOGE(SYSTEM_UI_TAG, "runtime stopped before home reload");
        return ESP_ERR_INVALID_STATE;
    }
    if (display_service_has_exclusive_session()) {
        /* Keep the current default screen valid until the exclusive owner releases it. */
        s_ui.home_reload_pending = true;
        system_ui_unlock();
        ESP_LOGI(SYSTEM_UI_TAG, "home reload deferred until exclusive display exits");
        return ESP_OK;
    }
    s_ui.home_reload_pending = false;
#if LV_USE_QRCODE
    bool was_network = system_ui_home_network_is_open_locked();
#endif
    system_ui_delete_home_locked();
    esp_err_t err = system_ui_create_home_locked();
    if (err != ESP_OK) {
        // Keep the home usable without app pages until the next successful registry reload.
        system_ui_delete_home_locked();
        esp_err_t fallback = create_home_screen_locked();
        if (fallback != ESP_OK) {
            system_ui_delete_home_locked();
            s_ui.home_theme_error = fallback;
        }
    }
#if LV_USE_QRCODE
    if (was_network && s_ui.home_screen) {
        system_ui_home_network_open_locked();
    }
#endif
    display_service_set_default_screen_locked(s_ui.home_screen);
    system_ui_unlock();
    return err;
}

void system_ui_delete_home_locked(void)
{
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_delete_locked();
#endif
    s_ui.theme_notice_ticks = 0;
    s_ui.home_network = (system_ui_home_network_t) {
        0
    };
    if (s_ui.home_clock_timer) {
        lv_timer_delete(s_ui.home_clock_timer);
        s_ui.home_clock_timer = NULL;
    }
    if (s_ui.home_screen) {
        display_service_set_default_screen_locked(NULL);
        lv_obj_delete(s_ui.home_screen);
    }
    system_ui_launcher_delete_locked();
    s_ui.home_screen = NULL;
    s_ui.home_tile = NULL;
    s_ui.tileview = NULL;
    s_ui.launcher_first_tile = NULL;
    s_ui.status_label = NULL;
    s_ui.time_label = NULL;
    s_ui.date_label = NULL;
}
