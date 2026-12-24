/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#if LV_USE_QRCODE
#include <stdio.h>

#define HOME_NETWORK_MAX_QR_SIDE 192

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

static lv_result_t update_ap_qr(system_ui_home_network_t *view, const system_ui_network_snapshot_t *network)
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
    lv_result_t result = lv_qrcode_update(view->qr, payload, end - payload);
    memset(payload, 0, sizeof(view->wifi_qr_payload));
    return result;
}

void system_ui_home_network_update_locked(void)
{
    system_ui_home_network_t *view = &s_ui.home_network;
    if (!view->qr) {
        return;
    }

    const system_ui_network_snapshot_t *network = &s_ui.network;
    lv_result_t result = LV_RESULT_INVALID;
    if (network->sta_connected && system_ui_has_ipv4_address(network->sta_ip)) {
        char url[sizeof("http:///") + SYSTEM_UI_IPV4_CAPACITY - 1];
        snprintf(url, sizeof(url), "http://%s/", network->sta_ip);
        result = lv_qrcode_update(view->qr, url, strlen(url));
        lv_label_set_text_fmt(view->name, "Wi-Fi: %s",
                              network->sta_ssid[0] ? network->sta_ssid : system_ui_caption("已连接", "Connected"));
        lv_label_set_text_fmt(view->address,
                              system_ui_caption("http://%s/\n请先让手机连接同一 Wi-Fi",
                                                "http://%s/\nJoin the same Wi-Fi first"),
                              network->sta_ip);
    } else if (network->ap_ssid[0] && system_ui_has_ipv4_address(network->ap_ip)) {
        if (network->ap_credentials_available) {
            result = update_ap_qr(view, network);
        }
        lv_label_set_text_fmt(view->name, "%s%s",
                              system_ui_caption("热点: ", "Hotspot: "),
                              network->ap_ssid);
        lv_label_set_text_fmt(view->address,
                              system_ui_caption("浏览器输入 http://%s\n并进入基本设置进行配网",
                                                "Open http://%s\nSet Wi-Fi in Basic Settings"),
                              network->ap_ip);
    } else {
        lv_label_set_text(view->name, system_ui_caption("等待网络就绪…", "Waiting for Wi-Fi"));
        lv_label_set_text(view->address, "");
    }

    const char *address = lv_label_get_text(view->address);
    lv_obj_set_flag(view->qr, LV_OBJ_FLAG_HIDDEN, result != LV_RESULT_OK);
    lv_obj_set_flag(view->address, LV_OBJ_FLAG_HIDDEN, !address || !address[0]);
}

bool system_ui_home_network_is_open_locked(void)
{
    return s_ui.home_network.qr != NULL;
}

static void close_card(system_ui_home_network_t *view)
{
    if (!view->content) {
        return;
    }
    lv_obj_clean(view->content);
    view->qr = NULL;
    view->name = NULL;
    view->address = NULL;
    system_ui_home_content_sync_locked();
    lv_obj_invalidate(view->content);
}

void system_ui_home_network_close_locked(void)
{
    if (!s_ui.home_network.qr) {
        return;
    }
    close_card(&s_ui.home_network);
}

static const lv_font_t *network_label_font(void)
{
    bool small = system_ui_short_side_from(s_ui.width, s_ui.height) < SYSTEM_UI_HOME_SMALL_TEXT_THRESHOLD;
    if (small && s_ui.launcher_font) {
        return s_ui.launcher_font;
    }
    return s_ui.font ? s_ui.font : lv_font_get_default();
}

static lv_obj_t *create_network_label(lv_obj_t *parent, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label) {
        // Keep the tint close to the text while allowing long SSIDs to scroll.
        int32_t pad = lv_obj_get_style_pad_row(parent, LV_PART_MAIN);
        lv_obj_set_style_max_width(label, lv_pct(100), 0);
        lv_obj_set_style_pad_hor(label, pad, 0);
        lv_obj_set_style_radius(label, pad, 0);
        lv_obj_set_style_bg_opa(label, LV_OPA_80, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(label, color, 0);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_text_font(label, network_label_font(), 0);
    }
    return label;
}

void system_ui_home_network_open_locked(void)
{
    system_ui_home_network_t *view = &s_ui.home_network;
    if (!view->content || view->qr) {
        return;
    }

    view->qr = lv_qrcode_create(view->content);
    view->name = create_network_label(view->content, lv_obj_get_style_text_color(s_ui.time_label, LV_PART_MAIN));
    view->address = create_network_label(view->content, lv_obj_get_style_text_color(s_ui.status_label, LV_PART_MAIN));
    if (!view->qr || !view->name || !view->address) {
        close_card(view);
        return;
    }
    lv_label_set_long_mode(view->address, LV_LABEL_LONG_WRAP);
    lv_qrcode_set_size(view->qr, view->qr_side);
    lv_qrcode_set_dark_color(view->qr, lv_color_black());
    lv_qrcode_set_light_color(view->qr, lv_color_white());
    lv_qrcode_set_quiet_zone(view->qr, true);
    lv_obj_remove_flag(view->qr, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    system_ui_home_content_sync_locked();
    system_ui_home_network_update_locked();
    lv_obj_invalidate(view->content);
}

static void toggle_home_content(lv_event_t *event)
{
    system_ui_home_network_t *view = lv_event_get_user_data(event);
    if (display_service_has_exclusive_session() || lv_tileview_get_tile_active(s_ui.tileview) != s_ui.home_tile) {
        return;
    }
    if (lv_event_get_code(event) == LV_EVENT_LONG_PRESSED) {
        if (!view->qr && s_ui.request_theme && !lv_obj_is_scrolling(s_ui.tileview)) {
            const system_ui_work_event_t work = {
                .type = SYSTEM_UI_WORK_EVENT_NEXT_THEME,
                .generation = s_ui.generation,
            };
            (void)system_ui_post_work_event(&work, 0);
        }
        return;
    }
    if (view->qr) {
        close_card(view);
        return;
    }
    system_ui_home_network_open_locked();
}

esp_err_t system_ui_home_network_create_locked(int32_t top, int32_t bottom, int32_t pad)
{
    system_ui_home_network_t *view = &s_ui.home_network;
    int32_t line_height = lv_font_get_line_height(network_label_font());
    int32_t row_gap = system_ui_max_i32(pad / 3, 4);
    /* Reserve room for the SSID line plus two hint lines so wrapped instructions stay clear of the QR. */
    view->qr_side = system_ui_min_i32(HOME_NETWORK_MAX_QR_SIDE, bottom - top - 3 * line_height - 2 * row_gap);
    if (view->qr_side <= 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    view->content = lv_obj_create(s_ui.home_tile);
    if (!view->content) {
        return ESP_ERR_NO_MEM;
    }
    lv_obj_remove_style_all(view->content);
    lv_obj_set_size(view->content, (int32_t)s_ui.width - 2 * pad, bottom - top);
    lv_obj_align(view->content, LV_ALIGN_TOP_MID, 0, top);
    lv_obj_set_flex_flow(view->content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(view->content, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(view->content, row_gap, 0);
    lv_obj_remove_flag(view->content, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_flag(view->content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
    system_ui_add_click_feedback(view->content);
    // Ignore LONG_PRESSED_REPEAT so a sustained press advances exactly once.
    if (!lv_obj_add_event_cb(view->content, toggle_home_content, LV_EVENT_SHORT_CLICKED, view) ||
            !lv_obj_add_event_cb(view->content, toggle_home_content, LV_EVENT_LONG_PRESSED, view)) {
        lv_obj_delete(view->content);
        view->content = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
#endif
