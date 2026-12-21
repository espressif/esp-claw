/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lobster_playback.h"
#include "src/misc/cache/instance/lv_image_cache.h"

#define HOME_LOBSTER_ACTIVITY_MS 50
#define HOME_LOBSTER_IDLE_FRAME_US INT64_C(200000)
#define HOME_LOBSTER_WORK_FRAME_US INT64_C(100000)
#define HOME_LOBSTER_US_PER_SECOND 1000000.0f
#define HOME_LOBSTER_MIN_PANEL_SIDE 240
#define HOME_LOBSTER_MAX_SCALE (LV_SCALE_NONE * 2)
#define HOME_LOBSTER_CAPTION_INSET_PCT 12
#define HOME_LOBSTER_CAPTION_MAX_WIDTH 400
#define HOME_LOBSTER_CAPTION_CAPACITY 32
#define HOME_LOBSTER_SAMPLE_US INT64_C(5000000)
#define HOME_LOBSTER_NETWORK_MAX_QR_SIDE 192
#define HOME_LOBSTER_WIFI_QR_CAPACITY (sizeof("WIFI:T:nopass;S:;P:;;") + \
                                       2 * (SYSTEM_UI_WIFI_SSID_CAPACITY + SYSTEM_UI_WIFI_PASSWORD_CAPACITY - 2))

struct system_ui_home_lobster_t {
    lobster_scene_t *scene;
    uint16_t *pixels;
    lv_image_dsc_t source;
    lv_obj_t *image;
    lv_obj_t *caption;
    lv_obj_t *content;
    lv_obj_t *network_qr;
    lv_obj_t *network_name;
    lv_obj_t *network_address;
    int32_t network_qr_side;
    char wifi_qr_payload[HOME_LOBSTER_WIFI_QR_CAPACITY];
    lv_timer_t *timer;
    lobster_playback_t playback;
    lobster_pose_t rendered_pose;
    int64_t rendered_at_us;
    bool rendered_blinking;
    size_t caption_subagents;
#if CONFIG_APP_AGENT_EVENT_LOG
    lv_display_t *display;
    int64_t sample_start_us;
    uint32_t presented_frames;
    bool frame_pending;
    bool sample_reported;
#endif
};

static char *append_wifi_qr_field(char *dest, const char *value)
{
    while (*value) {
        if (strchr("\\;,\":", *value)) {
            *dest++ = '\\';
        }
        *dest++ = *value++;
    }
    *dest++ = ';';
    return dest;
}

static lv_result_t update_ap_qr(system_ui_home_lobster_handle_t view, const system_ui_network_snapshot_t *network)
{
    char *payload = view->wifi_qr_payload;
    bool secured = network->ap_password[0] != '\0';
    char *end = payload + snprintf(payload, sizeof(view->wifi_qr_payload), "WIFI:T:%s;S:", secured ? "WPA" : "nopass");
    end = append_wifi_qr_field(end, network->ap_ssid);
    if (secured) {
        memcpy(end, "P:", sizeof("P:") - 1);
        end = append_wifi_qr_field(end + sizeof("P:") - 1, network->ap_password);
    }
    *end++ = ';';
    lv_result_t result = lv_qrcode_update(view->network_qr, payload, end - payload);
    memset(payload, 0, sizeof(view->wifi_qr_payload));
    return result;
}

void system_ui_home_lobster_update_network_locked(void)
{
    system_ui_home_lobster_handle_t view = s_ui.home_lobster;
    if (!view || !view->network_qr) {
        return;
    }

    const system_ui_network_snapshot_t *network = &s_ui.network;
    lv_result_t result = LV_RESULT_INVALID;
    if (network->sta_connected && system_ui_has_ipv4_address(network->sta_ip)) {
        char url[sizeof("http:///") + SYSTEM_UI_IPV4_CAPACITY - 1];
        snprintf(url, sizeof(url), "http://%s/", network->sta_ip);
        result = lv_qrcode_update(view->network_qr, url, strlen(url));
        lv_label_set_text_fmt(view->network_name, "Wi-Fi: %s",
                              network->sta_ssid[0] ? network->sta_ssid : "Connected");
        lv_label_set_text_fmt(view->network_address, "IP: %s", network->sta_ip);
    } else if (network->ap_ssid[0] && system_ui_has_ipv4_address(network->ap_ip)) {
        if (network->ap_credentials_available) {
            result = update_ap_qr(view, network);
        }
        lv_label_set_text_fmt(view->network_name, "Hotspot: %s", network->ap_ssid);
        lv_label_set_text_fmt(view->network_address, "http://%s/", network->ap_ip);
    } else {
        lv_label_set_text(view->network_name, "Waiting for Wi-Fi");
        lv_label_set_text(view->network_address, "");
    }

    lv_obj_set_flag(view->network_qr, LV_OBJ_FLAG_HIDDEN, result != LV_RESULT_OK);
    lv_obj_set_flag(view->network_address, LV_OBJ_FLAG_HIDDEN, !lv_label_get_text(view->network_address)[0]);
}

static void show_lobster(system_ui_home_lobster_handle_t view)
{
    lv_obj_clean(view->content);
    view->network_qr = NULL;
    view->network_name = NULL;
    view->network_address = NULL;
    lv_obj_remove_flag(view->image, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(view->caption, LV_OBJ_FLAG_HIDDEN);
    system_ui_home_sync_visibility_locked();
    lv_obj_invalidate(view->content);
}

static lv_obj_t *create_network_label(lv_obj_t *parent, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label) {
        lv_obj_set_width(label, lv_pct(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(label, color, 0);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        system_ui_apply_font(label);
    }
    return label;
}

static void toggle_home_content(lv_event_t *event)
{
    system_ui_home_lobster_handle_t view = lv_event_get_user_data(event);
    if (display_service_has_exclusive_session() ||
            lv_tileview_get_tile_active(s_ui.tileview) != s_ui.home_tile) {
        return;
    }
    if (view->network_qr) {
        show_lobster(view);
        return;
    }

    view->network_qr = lv_qrcode_create(view->content);
    view->network_name = create_network_label(view->content, system_ui_color(SYSTEM_UI_COLOR_TEXT));
    view->network_address = create_network_label(view->content, system_ui_color(SYSTEM_UI_COLOR_MUTED));
    if (!view->network_qr || !view->network_name || !view->network_address) {
        show_lobster(view);
        return;
    }
    lv_qrcode_set_size(view->network_qr, view->network_qr_side);
    lv_qrcode_set_dark_color(view->network_qr, lv_color_black());
    lv_qrcode_set_light_color(view->network_qr, lv_color_white());
    lv_qrcode_set_quiet_zone(view->network_qr, true);
    lv_obj_remove_flag(view->network_qr, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    system_ui_home_lobster_set_visible_locked(false);
    lv_obj_add_flag(view->image, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(view->caption, LV_OBJ_FLAG_HIDDEN);
    system_ui_home_lobster_update_network_locked();
    lv_obj_invalidate(view->content);
}

static const char *const captions[] = {
    [LOBSTER_CAPTION_NOT_READY] = "Agent not ready",
    [LOBSTER_CAPTION_IDLE] = "Agent idle",
    [LOBSTER_CAPTION_WORKING] = "Agent working",
    [LOBSTER_CAPTION_WAITING] = "Approval needed",
    [LOBSTER_CAPTION_SUCCEEDED] = "Agent finished",
    [LOBSTER_CAPTION_FAILED] = "Agent failed",
    [LOBSTER_CAPTION_CANCELLED] = "Agent cancelled",
    [LOBSTER_CAPTION_INTERRUPTED] = "Agent interrupted",
};

static void set_caption(system_ui_home_lobster_handle_t view, lobster_caption_t caption, size_t active_subagents)
{
    if (caption == LOBSTER_CAPTION_WORKING && active_subagents > 0) {
        char text[HOME_LOBSTER_CAPTION_CAPACITY];
        snprintf(text, sizeof(text), "Working (%u %s)", (unsigned)active_subagents,
                 active_subagents == 1 ? "subagent" : "subagents");
        lv_label_set_text(view->caption, text);
        return;
    }
    lv_label_set_text(view->caption, captions[caption]);
}

#if CONFIG_APP_AGENT_EVENT_LOG
static const char *const poses[] = {"IDLE", "HELLO", "WORK", "HAPPY"};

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
        ESP_LOGI(SYSTEM_UI_TAG, "Home lobster presented %" PRIu32 ".%" PRIu32 " fps, RGB565 buffer=%" PRIu32 " bytes",
                 fps_x10 / 10, fps_x10 % 10, view->source.data_size);
        view->sample_reported = true;
    }
}
#endif

void system_ui_home_lobster_set_visible_locked(bool visible)
{
    system_ui_home_lobster_handle_t view = s_ui.home_lobster;
    if (!view) {
        return;
    }
    bool pause = !visible || view->network_qr;
    if (lv_timer_get_paused(view->timer) == pause) {
        return;
    }
    if (!pause) {
        lv_timer_resume(view->timer);
        lv_timer_ready(view->timer);
        return;
    }
    lv_timer_pause(view->timer);
    view->playback.visible = false;
#if CONFIG_APP_AGENT_EVENT_LOG
    view->frame_pending = false;
    view->sample_start_us = 0;
    view->presented_frames = 0;
    view->sample_reported = false;
#endif
}

static void render_frame(lv_timer_t *timer)
{
    system_ui_home_lobster_handle_t view = lv_timer_get_user_data(timer);
    if (!s_ui.started || lv_obj_get_screen(view->image) != lv_screen_active() ||
            lv_tileview_get_tile_active(s_ui.tileview) != s_ui.home_tile ||
            display_service_has_exclusive_session()) {
        system_ui_home_lobster_set_visible_locked(false);
        return;
    }
    if (view->network_qr) {
        return;
    }

    system_ui_agent_activity_t activity;
    esp_err_t err = s_ui.get_agent_activity(&activity, s_ui.agent_activity_ctx);
    // The snapshot can contain a just-finished turn, so sample the clock after the read.
    int64_t now_us = esp_timer_get_time();
    if (err == ESP_OK) {
        bool entering = !view->playback.visible;
        lobster_caption_t previous_caption = view->playback.caption;
#if CONFIG_APP_AGENT_EVENT_LOG
        lobster_pose_t previous_pose = view->playback.pose;
        int64_t previous_start = view->playback.started_at_us;
#endif
        lobster_playback_update(&view->playback, &activity, now_us, esp_random);
        size_t shown_subagents = (view->playback.caption == LOBSTER_CAPTION_WORKING) ? activity.active_subagents : 0;
        if (entering || previous_caption != view->playback.caption || view->caption_subagents != shown_subagents) {
            set_caption(view, view->playback.caption, shown_subagents);
            view->caption_subagents = shown_subagents;
        }
#if CONFIG_APP_AGENT_EVENT_LOG
        if (entering || previous_pose != view->playback.pose || previous_start != view->playback.started_at_us) {
            ESP_LOGI(SYSTEM_UI_TAG, "Home lobster %s (%s)", poses[view->playback.pose], captions[view->playback.caption]);
        }
#endif
    }
    if (!view->playback.visible) {
        return;
    }

    // Sample captions every tick and draw the latest pose without replaying missed frames.
    lobster_pose_t pose = view->playback.pose;
    int64_t elapsed_us = now_us - view->playback.started_at_us;
    float seconds = (float)elapsed_us / HOME_LOBSTER_US_PER_SECOND;
    bool blinking = lobster_scene_is_blinking(seconds);
    // A blink is shorter than one idle frame. Include the first open-eyed frame too.
    if (view->rendered_pose == pose && !blinking && !view->rendered_blinking && (pose == LOBSTER_IDLE || pose == LOBSTER_WORK)) {
        int64_t interval_us = pose == LOBSTER_IDLE ? HOME_LOBSTER_IDLE_FRAME_US : HOME_LOBSTER_WORK_FRAME_US;
        int64_t frame_start_us = now_us - elapsed_us % interval_us;
        if (view->rendered_at_us >= frame_start_us) {
            return;
        }
    }
    if (lobster_scene_render(view->scene, view->pixels, LOBSTER_SURFACE_PIXELS, pose, seconds)) {
        view->rendered_pose = pose;
        view->rendered_at_us = now_us;
        view->rendered_blinking = blinking;
#if CONFIG_APP_AGENT_EVENT_LOG
        view->frame_pending = !view->sample_reported;
#endif
        lv_obj_invalidate(view->image);
    }
}

void system_ui_home_lobster_delete_locked(void)
{
    system_ui_home_lobster_handle_t view = s_ui.home_lobster;
    if (!view) {
        return;
    }
    s_ui.home_lobster = NULL;
    if (view->timer) {
        lv_timer_delete(view->timer);
    }
#if CONFIG_APP_AGENT_EVENT_LOG
    if (view->display) {
        lv_display_remove_event_cb_with_user_data(view->display, frame_presented, view);
    }
#endif
    if (view->caption) {
        lv_obj_delete(view->caption);
    }
    if (view->content) {
        lv_obj_delete(view->content);
    }
    if (view->image) {
        lv_obj_delete(view->image);
        lv_image_cache_drop(&view->source);
    }
    free(view->pixels);
    lobster_scene_destroy(view->scene);
    free(view);
}

esp_err_t system_ui_home_lobster_create_locked(int32_t top, int32_t pad)
{
    int32_t short_side = system_ui_short_side_from(s_ui.width, s_ui.height);
    if (!s_ui.get_agent_activity || short_side < HOME_LOBSTER_MIN_PANEL_SIDE) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    const lv_font_t *font = s_ui.font ? s_ui.font : lv_font_get_default();
    int32_t line_height = lv_font_get_line_height(font);
    int32_t caption_y = (int32_t)s_ui.height -
                        system_ui_max_i32(line_height + pad / 2,
                                          (int32_t)s_ui.height * HOME_LOBSTER_CAPTION_INSET_PCT / 100);
    int32_t bottom = caption_y - system_ui_clamp_i32(short_side / 30, 4, 16);
    int32_t available_width = (int32_t)s_ui.width - pad * 2;
    int32_t available_height = bottom - top;
    int32_t scale = system_ui_min_i32(available_width * LV_SCALE_NONE / LOBSTER_SURFACE_WIDTH,
                                      available_height * LV_SCALE_NONE / LOBSTER_SURFACE_HEIGHT);
    if (scale < LV_SCALE_NONE / 2) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    system_ui_home_lobster_handle_t view = calloc(1, sizeof(*view));
    if (!view) {
        return ESP_ERR_NO_MEM;
    }
    s_ui.home_lobster = view;
    view->scene = lobster_scene_create();
    view->pixels = heap_caps_malloc(LOBSTER_SURFACE_PIXELS * sizeof(*view->pixels), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!view->scene || !view->pixels) {
        goto no_memory;
    }
    view->rendered_pose = LOBSTER_IDLE;
    if (!lobster_scene_render(view->scene, view->pixels, LOBSTER_SURFACE_PIXELS, view->rendered_pose, 0)) {
        system_ui_home_lobster_delete_locked();
        return ESP_FAIL;
    }

    view->source = (lv_image_dsc_t) {
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = LOBSTER_SURFACE_WIDTH,
            .h = LOBSTER_SURFACE_HEIGHT,
            .stride = LOBSTER_SURFACE_WIDTH * sizeof(*view->pixels),
        },
        .data_size = LOBSTER_SURFACE_PIXELS * sizeof(*view->pixels),
        .data = (const uint8_t *)view->pixels,
    };
    view->image = lv_image_create(s_ui.home_tile);
    if (!view->image) {
        goto no_memory;
    }
    lv_image_set_src(view->image, &view->source);
    lv_image_set_antialias(view->image, false);
    scale = system_ui_min_i32(scale, HOME_LOBSTER_MAX_SCALE);
    lv_image_set_scale(view->image, scale);
    lv_obj_align(view->image, LV_ALIGN_CENTER, 0, (top + bottom - (int32_t)s_ui.height) / 2);
    lv_obj_remove_flag(view->image, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    view->caption = lv_label_create(s_ui.home_tile);
    if (!view->caption) {
        goto no_memory;
    }
    lv_label_set_text(view->caption, captions[LOBSTER_CAPTION_NOT_READY]);
    lv_obj_set_size(view->caption, system_ui_min_i32(available_width, HOME_LOBSTER_CAPTION_MAX_WIDTH), line_height);
    lv_label_set_long_mode(view->caption, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(view->caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(view->caption, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
    system_ui_apply_font(view->caption);
    lv_obj_align(view->caption, LV_ALIGN_TOP_MID, 0, caption_y);

    view->content = lv_obj_create(s_ui.home_tile);
    if (!view->content) {
        goto no_memory;
    }
    int32_t content_height = caption_y + line_height - top;
    int32_t row_gap = system_ui_max_i32(pad / 3, 4);
    view->network_qr_side = system_ui_min_i32(HOME_LOBSTER_NETWORK_MAX_QR_SIDE, content_height - 2 * (line_height + row_gap));
    lv_obj_remove_style_all(view->content);
    lv_obj_set_size(view->content, available_width, content_height);
    lv_obj_align(view->content, LV_ALIGN_TOP_MID, 0, top);
    lv_obj_set_flex_flow(view->content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(view->content, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(view->content, row_gap, 0);
    lv_obj_remove_flag(view->content, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_flag(view->content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    system_ui_add_click_feedback(view->content);
    lv_obj_add_event_cb(view->content, toggle_home_content, LV_EVENT_SHORT_CLICKED, view);

    view->timer = lv_timer_create(render_frame, HOME_LOBSTER_ACTIVITY_MS, view);
    if (!view->timer) {
        goto no_memory;
    }
#if CONFIG_APP_AGENT_EVENT_LOG
    view->display = lv_obj_get_display(s_ui.home_screen);
    lv_display_add_event_cb(view->display, frame_presented, LV_EVENT_REFR_READY, view);
#endif
    lv_obj_set_style_bg_color(s_ui.home_tile, lv_color_black(), 0);
    return ESP_OK;

no_memory:
    system_ui_home_lobster_delete_locked();
    return ESP_ERR_NO_MEM;
}
