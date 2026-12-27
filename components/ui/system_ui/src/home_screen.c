/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_screen.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "display_service.h"
#include "esp_check.h"
#include "esp_log.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "vibration_feedback.h"

#define SYSTEM_UI_HOME_CLOCK_CENTER_PCT 45
#define SYSTEM_UI_HOME_DATE_Y_PCT 56
#define SYSTEM_UI_HOME_COMPACT_TIME_WIDTH 104
#define SYSTEM_UI_HOME_COMPACT_DATE_WIDTH 176
#define SYSTEM_UI_HOME_COMPACT_CLOCK_HEIGHT 34
#define SYSTEM_UI_HOME_INLINE_TIME_MIN_WIDTH 240
#define SYSTEM_UI_HOME_INLINE_TIME_MAX_HEIGHT 320
#define SYSTEM_UI_HOME_CLOCK_CHECK_MS 1000
#define SYSTEM_UI_THEME_NOTICE_TICKS 2
#define SYSTEM_UI_HOME_CAPTION_INSET_PCT 12
#define HOME_DRAG_STALE_MS 100
#define HOME_SNAP_MIN_MS 130
#define HOME_SNAP_MAX_MS 400
#define HOME_SNAP_X1 LV_BEZIER_VAL_FLOAT(0.55)
#define HOME_SNAP_X2 LV_BEZIER_VAL_FLOAT(0.72)

static bool home_use_zh(const system_ui_home_t *home)
{
    return home->language == SYSTEM_UI_LANGUAGE_ZH_CN && system_ui_fonts_has_cjk(home->hooks.fonts);
}

static bool home_use_zh_cb(void *ctx)
{
    return home_use_zh(ctx);
}

static bool home_is_visible(const system_ui_home_t *home)
{
    return home->active && home->clock_timer && home->screen == lv_screen_active() &&
           home->tileview && lv_tileview_get_tile_active(home->tileview) == home->home_tile &&
           !display_service_has_exclusive_session();
}

static bool home_is_visible_cb(void *ctx)
{
    return home_is_visible(ctx);
}

static system_ui_home_layout_t compute_home_layout(const system_ui_home_t *home)
{
    int32_t width = (int32_t)home->width;
    int32_t height = (int32_t)home->height;
    int32_t short_side = system_ui_short_side_from(home->width, home->height);
    int32_t pad = system_ui_clamp_i32(short_side / 16, 14, 30);
    int32_t line_h = lv_font_get_line_height(system_ui_fonts_body(home->hooks.fonts, false));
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

static void set_label_text_if_changed(lv_obj_t *label, const char *text)
{
    if (!label) {
        return;
    }
    const char *current = lv_label_get_text(label);
    if (!current || strcmp(current, text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void update_clock_locked(system_ui_home_t *home)
{
    time_t now = time(NULL);
    struct tm tm_now = {0};
    char time_text[16];
    char date_text[32];

    bool zh = home_use_zh(home);
    if (now > 0 && localtime_r(&now, &tm_now)) {
        strftime(time_text, sizeof(time_text), "%H:%M", &tm_now);
        if (zh) {
            static const char *const s_weekdays_zh[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
            if (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) {
                snprintf(date_text, sizeof(date_text), "%d月%d日 %s",
                         tm_now.tm_mon + 1, tm_now.tm_mday, s_weekdays_zh[tm_now.tm_wday]);
            } else {
                snprintf(date_text, sizeof(date_text), "%d月%d日", tm_now.tm_mon + 1, tm_now.tm_mday);
            }
        } else {
            strftime(date_text, sizeof(date_text), "%a, %d %b", &tm_now);
        }
    } else {
        snprintf(time_text, sizeof(time_text), "--:--");
        snprintf(date_text, sizeof(date_text), "%s", zh ? "--月--日" : "---  --.--");
    }

    set_label_text_if_changed(home->time_label, time_text);
    set_label_text_if_changed(home->date_label, date_text);
}

static void set_visible_locked(system_ui_home_t *home, bool visible)
{
    if (visible) {
        update_clock_locked(home);
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_set_visible_locked(&home->scene_view, visible);
#endif
}

void system_ui_home_sync_visibility_locked(system_ui_home_t *home)
{
    if (!home) {
        return;
    }
    if (display_service_has_exclusive_session()) {
        system_ui_launcher_menu_close_locked(&home->launcher_menu);
    }
    set_visible_locked(home, home_is_visible(home));
}

static void home_clock_timer_cb(lv_timer_t *timer)
{
    system_ui_home_t *home = lv_timer_get_user_data(timer);
    if (home->theme_notice_ticks && --home->theme_notice_ticks == 0) {
        system_ui_home_update_status_locked(home);
    }
    // A display observer can time out. Recover on the existing 1 Hz tick without drawing hidden UI.
    system_ui_home_sync_visibility_locked(home);
}

static void home_visibility_event(lv_event_t *event)
{
    system_ui_home_t *home = lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_SCREEN_UNLOAD_START || code == LV_EVENT_VALUE_CHANGED) {
        system_ui_launcher_menu_close_locked(&home->launcher_menu);
    }
    // The outgoing screen can still be active at unload start.
    if (code == LV_EVENT_SCREEN_UNLOAD_START) {
        set_visible_locked(home, false);
    } else {
        system_ui_home_sync_visibility_locked(home);
    }
}

static void home_snap(lv_anim_t *snap, int32_t velocity, uint32_t elapsed)
{
    int32_t delta = snap->end_value - snap->start_value;
    if (!delta || !velocity || elapsed > HOME_DRAG_STALE_MS || (delta > 0) != (velocity > 0)) {
        // Keep LVGL's native return curve for elastic edges and paused drags.
        snap->act_time = LV_DEF_REFR_PERIOD;
        return;
    }

    // Start from the constant-deceleration duration (2d/v), bounded for short flicks and slow drags.
    int32_t duration = system_ui_clamp_i32(2000 * delta / velocity, HOME_SNAP_MIN_MS, HOME_SNAP_MAX_MS);
    // Match the initial slope vT/d. Shorten the first handle rather than overshoot the target.
    int32_t x1 = HOME_SNAP_X1;
    int32_t y1 = (int64_t)x1 * velocity * duration / (1000LL * delta);
    if (y1 > LV_BEZIER_VAL_MAX) {
        x1 = x1 * LV_BEZIER_VAL_MAX / y1;
        y1 = LV_BEZIER_VAL_MAX;
    }
    lv_anim_set_duration(snap, duration);
    lv_anim_set_bezier3_param(snap, x1, y1, HOME_SNAP_X2, LV_BEZIER_VAL_MAX);
    lv_anim_set_path_cb(snap, lv_anim_path_custom_bezier3);
    // A busy panel can take several nominal refresh periods between drag and release.
    snap->act_time = elapsed;
}

static void home_scroll(lv_event_t *event)
{
    system_ui_home_t *home = lv_event_get_user_data(event);
    lv_indev_t *input = lv_indev_active();
    if (!input || lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER || lv_indev_get_scroll_obj(input) != home->tileview) {
        return;
    }

    uint32_t now = lv_tick_get();
    uint32_t elapsed = now - home->drag_tick;
    if (lv_indev_get_state(input) == LV_INDEV_STATE_PRESSED) {
        if (lv_event_get_code(event) == LV_EVENT_SCROLL_BEGIN) {
            // BEGIN and the first SCROLL belong to the same pointer sample, even across a tick.
            home->drag_x = LV_COORD_MIN;
            home->drag_velocity = 0;
            return;
        }
        // Use content coordinates, matching LVGL's horizontal animation values.
        int32_t x = -lv_obj_get_scroll_x(home->tileview);
        if (home->drag_x == LV_COORD_MIN || elapsed > HOME_DRAG_STALE_MS) {
            home->drag_velocity = 0;
        } else if (elapsed) {
            int32_t velocity = (x - home->drag_x) * 1000 / (int32_t)elapsed;
            // Smooth sample jitter without carrying momentum across a reversal.
            if ((velocity > 0) == (home->drag_velocity > 0) && home->drag_velocity) {
                velocity = (velocity + home->drag_velocity) / 2;
            }
            home->drag_velocity = velocity;
        }
        home->drag_x = x;
        home->drag_tick = now;
        return;
    }

    lv_anim_t *snap = lv_event_get_param(event);
    if (lv_event_get_code(event) == LV_EVENT_SCROLL_BEGIN && snap && snap->act_time == 0) {
        home_snap(snap, home->drag_velocity, elapsed);
    }
}

void system_ui_home_update_status_locked(system_ui_home_t *home)
{
    if (!home) {
        return;
    }
    if (home->theme_notice_ticks) {
        set_label_text_if_changed(home->status_label, system_ui_home_theme_info(&home->theme)->name);
        return;
    }
    bool zh = home_use_zh(home);
    char status[96];
    if (home->network.sta_connected && home->network.ap_ssid[0]) {
        snprintf(status, sizeof(status), zh ? "Wi-Fi 已连  |  热点 %s" : "WIFI ON  |  AP %s", home->network.ap_ssid);
    } else if (home->network.sta_connected) {
        snprintf(status, sizeof(status), "%s", zh ? "Wi-Fi 已连" : "WIFI ON");
    } else if (home->network.ap_ssid[0]) {
        snprintf(status, sizeof(status), zh ? "Wi-Fi 未连  |  热点 %s" : "WIFI OFF  |  AP %s", home->network.ap_ssid);
    } else {
        snprintf(status, sizeof(status), "%s", zh ? "Wi-Fi 未连" : "WIFI OFF");
    }

    if (home->status_label) {
        // Keep scrolling unless the user can tap through to the full AP name.
        bool has_ap_card = home->touch_available && home->network_view.available &&
                           !home->network.sta_connected && system_ui_has_ipv4_address(home->network.ap_ip);
        lv_label_long_mode_t mode = has_ap_card ? LV_LABEL_LONG_DOT : LV_LABEL_LONG_SCROLL_CIRCULAR;
        if (lv_label_get_long_mode(home->status_label) != mode) {
            lv_label_set_long_mode(home->status_label, mode);
        }
        set_label_text_if_changed(home->status_label, status);
    }
}

static uint32_t compute_wallpaper_scale(const system_ui_home_t *home, const system_ui_home_theme_t *theme)
{
    if (theme->background_width == home->width && theme->background_height == home->height) {
        return LV_SCALE_NONE;
    }
    // The low-memory fallback retains the square source. Round up to cover both edges.
    uint32_t side = (uint32_t)system_ui_max_i32((int32_t)home->width, (int32_t)home->height);
    uint32_t src_side = (uint32_t)system_ui_max_i32(theme->background_width, theme->background_height);
    return src_side > 0 ? (side * LV_SCALE_NONE + src_side - 1) / src_side : LV_SCALE_NONE;
}

static void release_wallpaper_locked(system_ui_home_t *home)
{
    if (home->wallpaper) {
        lv_obj_delete(home->wallpaper);
        home->wallpaper = NULL;
    }
    if (home->wallpaper_dsc.data) {
        lv_image_cache_drop(&home->wallpaper_dsc);
        home->wallpaper_dsc = (lv_image_dsc_t) {
            0
        };
    }
}

static void apply_wallpaper_locked(system_ui_home_t *home, const system_ui_home_theme_t *theme)
{
    if (!system_ui_home_theme_is_scene(theme)) {
        release_wallpaper_locked(home);
        return;
    }
    if (home->wallpaper_dsc.data) {
        lv_image_cache_drop(&home->wallpaper_dsc);
        home->wallpaper_dsc = (lv_image_dsc_t) {
            0
        };
    }
    home->wallpaper_dsc = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = theme->background_width,
            .h = theme->background_height,
            .stride = theme->background_width * sizeof(uint16_t),
        },
        .data_size = (uint32_t)theme->background_width * (uint32_t)theme->background_height * sizeof(uint16_t),
        .data = (const uint8_t *)theme->background,
    };
    lv_image_set_src(home->wallpaper, &home->wallpaper_dsc);
    lv_image_set_scale(home->wallpaper, compute_wallpaper_scale(home, theme));
    lv_obj_center(home->wallpaper);
    lv_obj_invalidate(home->wallpaper);
}

static void sync_content_locked(system_ui_home_t *home)
{
    bool card = system_ui_home_network_is_open(&home->network_view);
    bool compact = false;
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_set_hidden_locked(&home->scene_view, card);
    compact = system_ui_scene_view_has_character(&home->scene_view);
#endif
    // The compact header remains above the network card.
    if (home->time_label) {
        lv_obj_set_flag(home->time_label, LV_OBJ_FLAG_HIDDEN, card && !compact);
    }
    if (!compact && home->date_label) {
        lv_obj_set_flag(home->date_label, LV_OBJ_FLAG_HIDDEN, card);
    }
    system_ui_home_sync_visibility_locked(home);
}

static void handle_content_gesture(lv_event_t *event)
{
    system_ui_home_t *home = lv_event_get_user_data(event);
    if (!home || !home->tileview || display_service_has_exclusive_session() ||
            lv_tileview_get_tile_active(home->tileview) != home->home_tile) {
        return;
    }
    if (lv_event_get_code(event) == LV_EVENT_LONG_PRESSED) {
        if (!system_ui_home_network_is_open(&home->network_view) &&
                !lv_obj_is_scrolling(home->tileview) &&
                home->hooks.on_next_theme) {
            home->hooks.on_next_theme(home->hooks.next_theme_ctx);
        }
        return;
    }
    system_ui_home_set_network_card_open_locked(home, !system_ui_home_network_is_open(&home->network_view));
}

static esp_err_t create_status_bar_locked(system_ui_home_t *home, const system_ui_home_layout_t *layout)
{
    lv_obj_t *bar = lv_obj_create(home->home_tile);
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
    home->status_label = lv_label_create(bar);
    ESP_RETURN_ON_FALSE(home->status_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create status failed");
    lv_obj_set_height(home->status_label, layout->status_h);
    lv_obj_set_style_text_color(home->status_label, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    lv_obj_set_style_text_align(home->status_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(home->hooks.fonts, home->status_label);
    return ESP_OK;
}

#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
static system_ui_scene_view_env_t build_scene_env(system_ui_home_t *home)
{
    return (system_ui_scene_view_env_t) {
        .home_tile = home->home_tile,
        .tileview = home->tileview,
        .screen_w = home->width,
        .screen_h = home->height,
        .font = system_ui_fonts_body(home->hooks.fonts, false),
        .get_agent_activity = home->hooks.get_agent_activity,
        .agent_activity_ctx = home->hooks.agent_activity_ctx,
        .is_home_visible = home_is_visible_cb,
        .use_zh = home_use_zh_cb,
        .host_ctx = home,
    };
}
#endif

static void create_content_host_locked(system_ui_home_t *home, const system_ui_home_layout_t *layout)
{
    if (system_ui_short_side_from(home->width, home->height) < SYSTEM_UI_HOME_MIN_PANEL_SIDE) {
        return;
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_env_t env = build_scene_env(home);
    if (system_ui_scene_view_create_locked(&home->scene_view, &env, layout) != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "Home activity unavailable");
    }
#endif
    int32_t top = layout->content_top;
    int32_t bottom = layout->caption_y + layout->line_h;
    int32_t row_gap = system_ui_max_i32(layout->pad / 3, 4);
    home->content_host = lv_obj_create(home->home_tile);
    if (!home->content_host) {
        ESP_LOGW(SYSTEM_UI_TAG, "Home content host unavailable");
        return;
    }
    lv_obj_remove_style_all(home->content_host);
    lv_obj_set_size(home->content_host, (int32_t)home->width - 2 * layout->pad, bottom - top);
    lv_obj_align(home->content_host, LV_ALIGN_TOP_MID, 0, top);
    lv_obj_set_flex_flow(home->content_host, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(home->content_host, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(home->content_host, row_gap, 0);
    lv_obj_remove_flag(home->content_host, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_flag(home->content_host, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    system_ui_add_click_feedback(home->content_host);
    // Ignore LONG_PRESSED_REPEAT so a sustained press advances exactly once.
    if (!lv_obj_add_event_cb(home->content_host, handle_content_gesture, LV_EVENT_SHORT_CLICKED, home) ||
            !lv_obj_add_event_cb(home->content_host, handle_content_gesture, LV_EVENT_LONG_PRESSED, home)) {
        lv_obj_delete(home->content_host);
        home->content_host = NULL;
        ESP_LOGW(SYSTEM_UI_TAG, "Home gesture handlers unavailable");
        return;
    }
    bool small = system_ui_short_side_from(home->width, home->height) < SYSTEM_UI_HOME_SMALL_TEXT_THRESHOLD;
    const lv_font_t *font = system_ui_fonts_body(home->hooks.fonts, small);
    (void)system_ui_home_network_configure(&home->network_view, home->width, home->height, top, bottom, layout->pad, font);
}

static esp_err_t apply_home_layout_locked(system_ui_home_t *home, const system_ui_home_layout_t *layout,
                                          system_ui_home_theme_t *theme, bool startup)
{
    // Pre-allocate the wallpaper object before touching the scene view so a failure leaves the live theme intact.
    lv_obj_t *created_wallpaper = NULL;
    if (system_ui_home_theme_is_scene(theme) && !home->wallpaper) {
        created_wallpaper = lv_image_create(home->screen);
        ESP_RETURN_ON_FALSE(created_wallpaper != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home wallpaper failed");
        lv_obj_move_to_index(created_wallpaper, 0);
        lv_image_set_antialias(created_wallpaper, false);
        lv_obj_remove_flag(created_wallpaper, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }

    bool compact = false;
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_env_t env = build_scene_env(home);
    esp_err_t theme_err = atomic_load(&home->theme_error);
    esp_err_t err = system_ui_scene_view_apply_locked(&home->scene_view, &env, layout, theme, startup,
                                                      &home->package_error, &theme_err);
    if (err != ESP_OK) {
        if (created_wallpaper) {
            lv_obj_delete(created_wallpaper);
            created_wallpaper = NULL;
        }
        return err;
    }
    if (startup) {
        atomic_store(&home->theme_error, theme_err);
    }
    compact = system_ui_scene_view_has_character(&home->scene_view);
#else
    if (startup) {
        atomic_store(&home->theme_error, home->package_error);
    }
#endif
    if (created_wallpaper) {
        home->wallpaper = created_wallpaper;
    }
    theme->clock_fallback = !compact && theme->kind != SYSTEM_UI_HOME_THEME_CLOCK;
    apply_wallpaper_locked(home, theme);
    bool scene = compact && system_ui_home_theme_is_scene(theme);
    bool small = scene && system_ui_short_side_from(home->width, home->height) < SYSTEM_UI_HOME_SMALL_TEXT_THRESHOLD;
    const lv_font_t *font = system_ui_fonts_body(home->hooks.fonts, small);
    int32_t line_h = lv_font_get_line_height(font);
    int32_t content_w = (int32_t)home->width - layout->pad * 2;
    int32_t time_w = system_ui_min_i32(content_w, small ? line_h * 5 / 2 : SYSTEM_UI_HOME_COMPACT_TIME_WIDTH);
    int32_t date_w = small ? line_h * 5 : SYSTEM_UI_HOME_COMPACT_DATE_WIDTH;
    int32_t status_w = content_w - (compact && layout->inline_time ? time_w : 0);
    system_ui_palette_t palette = system_ui_home_theme_palette(theme);
    lv_color_t backdrop = system_ui_color(palette.backdrop);
    lv_color_t muted = system_ui_color(palette.muted);
    lv_color_t text = system_ui_color(palette.text);

    lv_obj_set_width(lv_obj_get_parent(home->status_label), status_w);
    lv_obj_set_size(home->status_label, status_w, line_h);
    lv_obj_set_style_text_font(home->status_label, font, 0);
    lv_obj_set_style_text_font(home->date_label, font, 0);
    lv_obj_set_style_bg_color(home->screen, backdrop, 0);
    lv_obj_set_style_text_color(home->status_label, muted, 0);
    lv_obj_set_style_text_color(home->date_label, muted, 0);
    lv_obj_set_style_text_color(home->time_label, text, 0);
    system_ui_home_network_apply_palette_locked(&home->network_view, &palette);
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_style_caption_locked(&home->scene_view, home->height, layout, font, scene ? text : muted, scene);
#endif

    if (compact) {
        bool date = !layout->inline_time && content_w >= time_w + date_w;
        int32_t y = layout->compact_y + (layout->compact_h - line_h) / 2;
        lv_obj_set_size(home->time_label, time_w, line_h);
        lv_obj_set_style_text_font(home->time_label, font, 0);
        if (layout->inline_time) {
            lv_obj_align(home->time_label, LV_ALIGN_TOP_RIGHT, -layout->pad, y);
        } else {
            lv_obj_align(home->time_label, LV_ALIGN_TOP_MID, date ? -date_w / 2 : 0, y);
        }
        lv_obj_set_width(home->date_label, date_w);
        lv_obj_align(home->date_label, LV_ALIGN_TOP_MID, time_w / 2, y);
        lv_obj_set_flag(home->date_label, LV_OBJ_FLAG_HIDDEN, !date);
    } else {
        lv_obj_set_size(home->time_label, layout->clock_w, layout->clock_h);
        lv_obj_set_style_text_font(home->time_label, system_ui_fonts_clock(home->hooks.fonts), 0);
        lv_obj_align(home->time_label, LV_ALIGN_TOP_MID, 0, layout->clock_y);
        lv_obj_set_width(home->date_label, layout->clock_w);
        lv_obj_align(home->date_label, LV_ALIGN_TOP_MID, 0, layout->date_y);
    }
    sync_content_locked(home);
    return ESP_OK;
}

static esp_err_t create_home_tile_locked(system_ui_home_t *home)
{
    system_ui_home_layout_t layout = compute_home_layout(home);
    // Allow dragging both ways so a partial swipe can be reversed while keeping elastic edges.
    lv_dir_t dir = system_ui_launcher_app_count(&home->launcher) > 0 ? LV_DIR_HOR : LV_DIR_NONE;

    /* The home page is the first tile; launcher pages, when present, sit to the right. */
    home->home_tile = lv_tileview_add_tile(home->tileview, 0, 0, dir);
    ESP_RETURN_ON_FALSE(home->home_tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home tile failed");
    // Keep the shared wallpaper visible; the QR code supplies its own white quiet zone.
    lv_obj_set_style_bg_opa(home->home_tile, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(home->home_tile, 0, 0);
    lv_obj_set_style_pad_all(home->home_tile, 0, 0);
    lv_obj_clear_flag(home->home_tile, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(home->hooks.fonts, home->home_tile);

    create_content_host_locked(home, &layout);
    ESP_RETURN_ON_ERROR(create_status_bar_locked(home, &layout), SYSTEM_UI_TAG, "create status bar failed");

    home->time_label = lv_label_create(home->home_tile);
    ESP_RETURN_ON_FALSE(home->time_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create time failed");
    lv_label_set_long_mode(home->time_label, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_align(home->time_label, LV_TEXT_ALIGN_CENTER, 0);

    home->date_label = lv_label_create(home->home_tile);
    ESP_RETURN_ON_FALSE(home->date_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create date failed");
    lv_obj_set_style_text_align(home->date_label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_font(home->hooks.fonts, home->date_label);
    ESP_RETURN_ON_ERROR(apply_home_layout_locked(home, &layout, &home->theme, true), SYSTEM_UI_TAG, "apply home layout failed");

    home->clock_timer = lv_timer_create(home_clock_timer_cb, SYSTEM_UI_HOME_CLOCK_CHECK_MS, home);
    ESP_RETURN_ON_FALSE(home->clock_timer != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home clock timer failed");
    system_ui_home_update_status_locked(home);
    update_clock_locked(home);
    return ESP_OK;
}

static void on_launcher_long_press(const system_ui_launcher_app_t *app, void *ctx)
{
    system_ui_home_t *home = ctx;
    if (!home || !app || !home->screen || !app->card || display_service_has_exclusive_session()) {
        return;
    }
    system_ui_palette_t palette = system_ui_home_theme_palette(&home->theme);
    esp_err_t err = system_ui_launcher_menu_open_locked(&home->launcher_menu, home->screen, app, &palette,
                                                        home->hooks.fonts, home->width, home->height,
                                                        home_use_zh(home), home->hooks.on_launcher_remove,
                                                        home->hooks.launcher_remove_ctx);
    if (err != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "open launcher menu failed: %s", esp_err_to_name(err));
        return;
    }
    lv_obj_remove_state(app->card, LV_STATE_PRESSED);
    lv_indev_t *indev = lv_indev_active();
    if (indev) {
        lv_indev_wait_release(indev);
    }
}

static esp_err_t create_home_screen_locked(system_ui_home_t *home)
{
    system_ui_palette_t palette = system_ui_home_theme_palette(&home->theme);
    home->screen = lv_obj_create(NULL);
    ESP_RETURN_ON_FALSE(home->screen != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create home failed");
    lv_obj_set_style_bg_color(home->screen, system_ui_color(palette.backdrop), 0);
    lv_obj_set_style_bg_opa(home->screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(home->screen, 0, 0);
    lv_obj_set_style_pad_all(home->screen, 0, 0);
    lv_obj_clear_flag(home->screen, LV_OBJ_FLAG_SCROLLABLE);

    home->tileview = lv_tileview_create(home->screen);
    ESP_RETURN_ON_FALSE(home->tileview != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create tileview failed");
    lv_obj_set_size(home->tileview, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(home->tileview, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(home->tileview, 0, 0);
    lv_obj_set_style_pad_all(home->tileview, 0, 0);
    lv_obj_set_scrollbar_mode(home->tileview, LV_SCROLLBAR_MODE_OFF);
    // Invisible scrollbar state transitions can invalidate the entire viewport on release.
    lv_obj_remove_style(home->tileview, NULL, LV_PART_SCROLLBAR | LV_STATE_ANY);
    ESP_RETURN_ON_FALSE(lv_obj_add_event_cb(home->tileview, home_scroll, LV_EVENT_SCROLL_BEGIN, home) &&
                        lv_obj_add_event_cb(home->tileview, home_scroll, LV_EVENT_SCROLL, home),
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "register desktop snap failed");

    ESP_RETURN_ON_ERROR(create_home_tile_locked(home), SYSTEM_UI_TAG, "create home tile failed");
    const system_ui_launcher_callbacks_t launcher_cbs = {
        .on_tap = home->hooks.on_launcher_tap,
        .tap_ctx = home->hooks.launcher_tap_ctx,
        .on_long_press = on_launcher_long_press,
        .long_press_ctx = home,
    };
    ESP_RETURN_ON_ERROR(system_ui_launcher_create_pages_locked(&home->launcher, home->tileview,
                                                               home->width, home->height, home->hooks.fonts,
                                                               &home->theme, &launcher_cbs),
                        SYSTEM_UI_TAG, "create launcher pages failed");
    ESP_RETURN_ON_FALSE(lv_obj_add_event_cb(home->screen, home_visibility_event, LV_EVENT_SCREEN_UNLOAD_START, home) &&
                        lv_obj_add_event_cb(home->screen, home_visibility_event, LV_EVENT_SCREEN_LOADED, home) &&
                        lv_obj_add_event_cb(home->tileview, home_visibility_event, LV_EVENT_VALUE_CHANGED, home),
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "register home visibility events failed");
    lv_tileview_set_tile(home->tileview, home->home_tile, LV_ANIM_OFF);
    system_ui_load_screen_locked(home->screen);
    return ESP_OK;
}

esp_err_t system_ui_home_create_locked(system_ui_home_t *home)
{
    if (!home) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(system_ui_launcher_load_locked(&home->launcher, home->width, home->height, home->hooks.fonts),
                        SYSTEM_UI_TAG, "load launcher failed");
    return create_home_screen_locked(home);
}

void system_ui_home_delete_locked(system_ui_home_t *home)
{
    if (!home) {
        return;
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_delete_locked(&home->scene_view);
#endif
    home->active = false;
    home->theme_notice_ticks = 0;
    system_ui_launcher_menu_close_locked(&home->launcher_menu);
    system_ui_home_network_close_locked(&home->network_view, home->content_host);
    home->network_view = (system_ui_home_network_t) {
        0
    };
    memset(home->network.ap_password, 0, sizeof(home->network.ap_password));
    if (home->clock_timer) {
        lv_timer_delete(home->clock_timer);
        home->clock_timer = NULL;
    }
    release_wallpaper_locked(home);
    if (home->screen) {
        display_service_set_default_screen_locked(NULL);
        lv_obj_delete(home->screen);
        home->screen = NULL;
    }
    system_ui_launcher_destroy_pages_locked(&home->launcher);
    home->home_tile = NULL;
    home->tileview = NULL;
    home->content_host = NULL;
    home->status_label = NULL;
    home->time_label = NULL;
    home->date_label = NULL;
}

void system_ui_home_release_detached(system_ui_home_t *home)
{
    if (!home) {
        return;
    }
    system_ui_home_theme_release(&home->theme);
    system_ui_launcher_release_detached(&home->launcher);
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_home_lobster_release_detached(&home->scene_view.lobster);
#endif
    memset(home, 0, sizeof(*home));
}

static bool network_snapshot_equal(const system_ui_network_snapshot_t *a, const system_ui_network_snapshot_t *b)
{
    return a->sta_connected == b->sta_connected &&
           a->ap_credentials_available == b->ap_credentials_available &&
           strcmp(a->sta_ssid, b->sta_ssid) == 0 &&
           strcmp(a->sta_ip, b->sta_ip) == 0 &&
           strcmp(a->ap_ssid, b->ap_ssid) == 0 &&
           strcmp(a->ap_ip, b->ap_ip) == 0 &&
           strcmp(a->ap_password, b->ap_password) == 0;
}

void system_ui_home_set_network_locked(system_ui_home_t *home, const system_ui_network_snapshot_t *network)
{
    if (!home || !network || network_snapshot_equal(&home->network, network)) {
        return;
    }
    home->network = *network;
    system_ui_home_update_status_locked(home);
    system_ui_home_network_update_locked(&home->network_view, &home->network, home_use_zh(home));
}

void system_ui_home_set_network_card_open_locked(system_ui_home_t *home, bool open)
{
    if (!home) {
        return;
    }
    if (open) {
        if (!home->content_host || !home->network_view.available) {
            return;
        }
        system_ui_palette_t palette = system_ui_home_theme_palette(&home->theme);
        bool small = system_ui_short_side_from(home->width, home->height) < SYSTEM_UI_HOME_SMALL_TEXT_THRESHOLD;
        const lv_font_t *font = system_ui_fonts_body(home->hooks.fonts, small);
        if (system_ui_home_network_open_locked(&home->network_view, home->content_host, &palette,
                                               &home->network, font, home_use_zh(home)) == ESP_OK) {
            sync_content_locked(home);
        }
    } else {
        system_ui_home_network_close_locked(&home->network_view, home->content_host);
        sync_content_locked(home);
    }
}

bool system_ui_home_is_network_card_open(const system_ui_home_t *home)
{
    return home && system_ui_home_network_is_open(&home->network_view);
}

void system_ui_home_apply_language_locked(system_ui_home_t *home, system_ui_language_t language)
{
    if (!home || home->language == language) {
        return;
    }
    home->language = language;
    system_ui_home_update_status_locked(home);
    update_clock_locked(home);
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_scene_view_refresh_language_locked(&home->scene_view, home_use_zh(home));
#endif
    system_ui_home_network_update_locked(&home->network_view, &home->network, home_use_zh(home));
    system_ui_launcher_menu_set_language_locked(&home->launcher_menu, home_use_zh(home));
}

esp_err_t system_ui_home_commit_theme_locked(system_ui_home_t *home, system_ui_home_theme_t *next_theme)
{
    if (!home || !next_theme || !home->clock_timer || display_service_has_exclusive_session()) {
        return ESP_ERR_INVALID_STATE;
    }
    system_ui_home_layout_t layout = compute_home_layout(home);
    esp_err_t err = apply_home_layout_locked(home, &layout, next_theme, false);
    if (err != ESP_OK) {
        return err;
    }
    system_ui_home_theme_t previous = home->theme;
    home->theme = *next_theme;
    *next_theme = previous;
    home->package_error = ESP_OK;
    atomic_store(&home->theme_error, ESP_OK);
    system_ui_launcher_menu_close_locked(&home->launcher_menu);
    system_ui_launcher_apply_theme_locked(&home->launcher, home->width, home->height, home->hooks.fonts, &home->theme);
    home->theme_cursor[0] = '\0';
    home->theme_notice_ticks = SYSTEM_UI_THEME_NOTICE_TICKS;
    system_ui_home_update_status_locked(home);
    return ESP_OK;
}

esp_err_t system_ui_home_reload_locked(system_ui_home_t *home)
{
    if (!home) {
        return ESP_ERR_INVALID_ARG;
    }
    bool was_network = system_ui_home_is_network_card_open(home);
    int saved_launcher_page = -1;
    if (home->tileview && home->launcher.pages) {
        lv_obj_t *active_tile = lv_tileview_get_tile_active(home->tileview);
        for (size_t i = 0; i < home->launcher.page_count; ++i) {
            if (home->launcher.pages[i].tile == active_tile) {
                saved_launcher_page = (int)i;
                break;
            }
        }
    }
    system_ui_network_snapshot_t saved_network = home->network;
    system_ui_home_delete_locked(home);
    home->network = saved_network;
    esp_err_t err = system_ui_home_create_locked(home);
    if (err != ESP_OK) {
        // Keep the home usable without app pages until the next successful registry reload.
        system_ui_home_delete_locked(home);
        home->network = saved_network;
        esp_err_t fallback = create_home_screen_locked(home);
        if (fallback != ESP_OK) {
            system_ui_home_delete_locked(home);
            atomic_store(&home->theme_error, fallback);
        }
    }
    if (home->screen) {
        home->active = true;
        if (was_network) {
            system_ui_home_set_network_card_open_locked(home, true);
        }
        if (saved_launcher_page >= 0 && home->tileview && home->launcher.pages && home->launcher.page_count > 0) {
            size_t target = (size_t)saved_launcher_page;
            if (target >= home->launcher.page_count) {
                target = home->launcher.page_count - 1;
            }
            lv_tileview_set_tile(home->tileview, home->launcher.pages[target].tile, LV_ANIM_OFF);
        }
        system_ui_home_sync_visibility_locked(home);
    }
    display_service_set_default_screen_locked(home->screen);
    return err;
}

bool system_ui_home_can_cycle_theme_locked(const system_ui_home_t *home)
{
    return home && home->home_tile && home->tileview &&
           !system_ui_home_is_network_card_open(home) &&
           !display_service_has_exclusive_session() &&
           !lv_obj_is_scrolling(home->tileview) &&
           lv_tileview_get_tile_active(home->tileview) == home->home_tile;
}

esp_err_t system_ui_home_theme_error(const system_ui_home_t *home)
{
    return home ? atomic_load(&home->theme_error) : ESP_ERR_INVALID_STATE;
}
