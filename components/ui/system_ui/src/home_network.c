/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_network.h"

#if LV_USE_QRCODE
#include <stdio.h>

#define HOME_NETWORK_QR_CAP_MIN 192
#define HOME_NETWORK_QR_CAP_MAX 260

static const char *network_caption(bool use_zh, const char *zh, const char *en)
{
    return use_zh ? zh : en;
}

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

void system_ui_home_network_update_locked(system_ui_home_network_t *view,
                                          const system_ui_network_snapshot_t *network,
                                          bool use_zh)
{
    if (!view || !view->qr || !network) {
        return;
    }

    lv_result_t result = LV_RESULT_INVALID;
    if (network->sta_connected && system_ui_has_ipv4_address(network->sta_ip)) {
        char url[sizeof("http:///") + SYSTEM_UI_IPV4_CAPACITY - 1];
        snprintf(url, sizeof(url), "http://%s/", network->sta_ip);
        result = lv_qrcode_update(view->qr, url, strlen(url));
        lv_label_set_text_fmt(view->name, "Wi-Fi: %s",
                              network->sta_ssid[0] ? network->sta_ssid : network_caption(use_zh, "已连接", "Connected"));
        lv_label_set_text_fmt(view->address,
                              network_caption(use_zh, "http://%s/\n请先让手机连接同一 Wi-Fi",
                                              "http://%s/\nJoin the same Wi-Fi first"),
                              network->sta_ip);
    } else if (network->ap_ssid[0] && system_ui_has_ipv4_address(network->ap_ip)) {
        if (network->ap_credentials_available) {
            result = update_ap_qr(view, network);
        }
        lv_label_set_text_fmt(view->name, "%s%s",
                              network_caption(use_zh, "热点: ", "Hotspot: "),
                              network->ap_ssid);
        lv_label_set_text_fmt(view->address,
                              network_caption(use_zh, "浏览器输入 http://%s\n并进入基本设置进行配网",
                                              "Open http://%s\nSet Wi-Fi in Basic Settings"),
                              network->ap_ip);
    } else {
        lv_label_set_text(view->name, network_caption(use_zh, "等待网络就绪…", "Waiting for Wi-Fi"));
        lv_label_set_text(view->address, "");
    }

    const char *address = lv_label_get_text(view->address);
    lv_obj_set_flag(view->qr, LV_OBJ_FLAG_HIDDEN, result != LV_RESULT_OK);
    lv_obj_set_flag(view->address, LV_OBJ_FLAG_HIDDEN, !address || !address[0]);
}

bool system_ui_home_network_is_open(const system_ui_home_network_t *view)
{
    return view && view->qr != NULL;
}

void system_ui_home_network_close_locked(system_ui_home_network_t *view, lv_obj_t *host)
{
    if (!view || (!view->qr && !view->name && !view->address)) {
        return;
    }
    if (host) {
        lv_obj_clean(host);
        lv_obj_invalidate(host);
    }
    view->qr = NULL;
    view->name = NULL;
    view->address = NULL;
}

void system_ui_home_network_apply_palette_locked(system_ui_home_network_t *view,
                                                 const system_ui_palette_t *palette)
{
    if (!view || !view->qr || !palette) {
        return;
    }
    lv_color_t tint = system_ui_color(palette->backdrop);
    lv_obj_set_style_text_color(view->name, system_ui_color(palette->text), 0);
    lv_obj_set_style_bg_color(view->name, tint, 0);
    lv_obj_set_style_text_color(view->address, system_ui_color(palette->muted), 0);
    lv_obj_set_style_bg_color(view->address, tint, 0);
}

static lv_obj_t *create_network_label(lv_obj_t *parent, lv_color_t color, lv_color_t bg, const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label) {
        // Keep the tint close to the text while allowing long SSIDs to scroll.
        int32_t pad = lv_obj_get_style_pad_row(parent, LV_PART_MAIN);
        lv_obj_set_style_max_width(label, lv_pct(100), 0);
        lv_obj_set_style_pad_hor(label, pad, 0);
        lv_obj_set_style_radius(label, pad, 0);
        lv_obj_set_style_bg_color(label, bg, 0);
        lv_obj_set_style_bg_opa(label, LV_OPA_80, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(label, color, 0);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        if (font) {
            lv_obj_set_style_text_font(label, font, 0);
        }
    }
    return label;
}

bool system_ui_home_network_configure(system_ui_home_network_t *view,
                                      uint32_t width,
                                      uint32_t height,
                                      int32_t top,
                                      int32_t bottom,
                                      int32_t pad,
                                      const lv_font_t *font)
{
    if (!view) {
        return false;
    }
    int32_t line_height = lv_font_get_line_height(font ? font : lv_font_get_default());
    int32_t row_gap = system_ui_max_i32(pad / 3, 4);
    /* Reserve room for the SSID line plus two hint lines so wrapped instructions stay clear of the QR. */
    int32_t max_qr = system_ui_clamp_i32(system_ui_short_side_from(width, height) / 2,
                                         HOME_NETWORK_QR_CAP_MIN, HOME_NETWORK_QR_CAP_MAX);
    int32_t avail_w = (int32_t)width - 2 * pad;
    int32_t avail_h = bottom - top - 3 * line_height - 2 * row_gap;
    view->qr_side = system_ui_min_i32(max_qr, system_ui_min_i32(avail_w, avail_h));
    view->available = view->qr_side > 0;
    return view->available;
}

esp_err_t system_ui_home_network_open_locked(system_ui_home_network_t *view,
                                             lv_obj_t *host,
                                             const system_ui_palette_t *palette,
                                             const system_ui_network_snapshot_t *network,
                                             const lv_font_t *font,
                                             bool use_zh)
{
    if (!view || !host || !palette || !network) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!view->available) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (view->qr) {
        return ESP_OK;
    }

    lv_color_t tint = system_ui_color(palette->backdrop);
    view->qr = lv_qrcode_create(host);
    view->name = create_network_label(host, system_ui_color(palette->text), tint, font);
    view->address = create_network_label(host, system_ui_color(palette->muted), tint, font);
    if (!view->qr || !view->name || !view->address) {
        system_ui_home_network_close_locked(view, host);
        return ESP_ERR_NO_MEM;
    }
    lv_label_set_long_mode(view->address, LV_LABEL_LONG_WRAP);
    lv_qrcode_set_size(view->qr, view->qr_side);
    lv_qrcode_set_dark_color(view->qr, lv_color_black());
    lv_qrcode_set_light_color(view->qr, lv_color_white());
    lv_qrcode_set_quiet_zone(view->qr, true);
    lv_obj_remove_flag(view->qr, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    system_ui_home_network_update_locked(view, network, use_zh);
    lv_obj_invalidate(host);
    return ESP_OK;
}

#else

bool system_ui_home_network_configure(system_ui_home_network_t *view,
                                      uint32_t width,
                                      uint32_t height,
                                      int32_t top,
                                      int32_t bottom,
                                      int32_t pad,
                                      const lv_font_t *font)
{
    (void)width;
    (void)height;
    (void)top;
    (void)bottom;
    (void)pad;
    (void)font;
    if (view) {
        view->available = false;
        view->qr_side = 0;
    }
    return false;
}

esp_err_t system_ui_home_network_open_locked(system_ui_home_network_t *view,
                                             lv_obj_t *host,
                                             const system_ui_palette_t *palette,
                                             const system_ui_network_snapshot_t *network,
                                             const lv_font_t *font,
                                             bool use_zh)
{
    (void)view;
    (void)host;
    (void)palette;
    (void)network;
    (void)font;
    (void)use_zh;
    return ESP_ERR_NOT_SUPPORTED;
}

void system_ui_home_network_update_locked(system_ui_home_network_t *view,
                                          const system_ui_network_snapshot_t *network,
                                          bool use_zh)
{
    (void)view;
    (void)network;
    (void)use_zh;
}

void system_ui_home_network_apply_palette_locked(system_ui_home_network_t *view,
                                                 const system_ui_palette_t *palette)
{
    (void)view;
    (void)palette;
}

void system_ui_home_network_close_locked(system_ui_home_network_t *view, lv_obj_t *host)
{
    (void)view;
    (void)host;
}

bool system_ui_home_network_is_open(const system_ui_home_network_t *view)
{
    (void)view;
    return false;
}

#endif
