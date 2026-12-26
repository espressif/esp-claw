/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "app_registry.h"
#include "home_theme.h"
#include "lvgl.h"
#include "sdkconfig.h"
#include "system_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_UI_TAG "system_ui"
#define SYSTEM_UI_LANGUAGE_ZH_CN_CODE "zh-cn"

#define SYSTEM_UI_DEFAULT_BUFFER_LINES 40
#define SYSTEM_UI_DEFAULT_TICK_MS 5
#define SYSTEM_UI_DEFAULT_TASK_PERIOD_MS 10
#define SYSTEM_UI_STOP_TIMEOUT_MS 5000
#define SYSTEM_UI_DEFAULT_FONT_PATH "fonts/NotoSansSC-Regular-sub.ttf"
#define SYSTEM_UI_DEFAULT_FONT_SIZE 24
#define SYSTEM_UI_HOME_SMALL_TEXT_THRESHOLD 360
#define SYSTEM_UI_CLOCK_FONT_SIZE 72
#define SYSTEM_UI_PATH_MAX 256
#define SYSTEM_UI_LAUNCHER_ID_LEN 64
#define SYSTEM_UI_LAUNCHER_TITLE_LEN APP_REGISTRY_LAUNCHER_TITLE_BYTES
#define SYSTEM_UI_LAUNCHER_ARGS_LEN APP_REGISTRY_LAUNCHER_ARGS_BYTES
#define SYSTEM_UI_LAUNCHER_MAX_TILES 16
#define SYSTEM_UI_EVENT_QUEUE_LEN 12

#define SYSTEM_UI_WIFI_SSID_CAPACITY 33
#define SYSTEM_UI_WIFI_PASSWORD_CAPACITY 64
#define SYSTEM_UI_IPV4_CAPACITY 16

static inline lv_color_t system_ui_color(uint32_t hex)
{
    return lv_color_hex(hex);
}

static inline int32_t system_ui_min_i32(int32_t a, int32_t b)
{
    return a < b ? a : b;
}

static inline int32_t system_ui_max_i32(int32_t a, int32_t b)
{
    return a > b ? a : b;
}

static inline int32_t system_ui_clamp_i32(int32_t value, int32_t min_value, int32_t max_value)
{
    if (value < min_value) {
        return min_value;
    }
    if (value > max_value) {
        return max_value;
    }
    return value;
}

static inline int32_t system_ui_short_side_from(uint32_t width, uint32_t height)
{
    return system_ui_min_i32((int32_t)width, (int32_t)height);
}

static inline bool system_ui_has_ipv4_address(const char *ip)
{
    return ip && ip[0] != '\0' && strcmp(ip, "0.0.0.0") != 0;
}

typedef struct {
    bool sta_connected;
    bool ap_credentials_available;
    char sta_ssid[SYSTEM_UI_WIFI_SSID_CAPACITY];
    char sta_ip[SYSTEM_UI_IPV4_CAPACITY];
    char ap_ssid[SYSTEM_UI_WIFI_SSID_CAPACITY];
    char ap_ip[SYSTEM_UI_IPV4_CAPACITY];
    char ap_password[SYSTEM_UI_WIFI_PASSWORD_CAPACITY];
} system_ui_network_snapshot_t;

typedef struct {
    int32_t pad;
    int32_t header_y;
    int32_t status_h;
    int32_t clock_y;
    int32_t clock_w;
    int32_t clock_h;
    int32_t date_y;
    int32_t line_h;
    int32_t compact_y;
    int32_t compact_h;
    int32_t content_top;
    int32_t content_bottom;
    int32_t caption_y;
    bool inline_time;
} system_ui_home_layout_t;

typedef struct {
    bool scene_supported;
    uint32_t generation;
    esp_err_t theme_error;
    char current_theme_id[SYSTEM_UI_THEME_ID_CAPACITY];
} system_ui_settings_snapshot_t;

/* Narrow runtime hooks used by settings and theme catalog without exposing global UI state. */
bool system_ui_runtime_scene_supported(void);
esp_err_t system_ui_runtime_list_theme_capability(bool *out_scene_supported);
esp_err_t system_ui_runtime_snapshot_for_settings(system_ui_settings_snapshot_t *out);
esp_err_t system_ui_runtime_apply_settings(uint32_t generation, system_ui_theme_change_handle_t theme,
                                           const char *target_theme_id, system_ui_language_t language);

esp_err_t system_ui_lock(void);
void system_ui_unlock(void);
void system_ui_load_screen_locked(lv_obj_t *screen);

#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
esp_err_t system_ui_scene_append_themes(system_ui_theme_info_t **items, size_t *count);
esp_err_t system_ui_scene_load(const char *id, uint32_t width, uint32_t height, system_ui_home_theme_t *out);
#endif

#ifdef __cplusplus
}
#endif
