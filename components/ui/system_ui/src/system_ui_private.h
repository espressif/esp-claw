/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdatomic.h>

#include "sdkconfig.h"
#include "system_ui.h"
#include "home_theme.h"
#include "app_registry.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "claw_utils_font.h"
#include "display_service.h"
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
#include "scene/lobster/lobster_playback.h"
#endif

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

#ifndef SYSTEM_UI_THEME_PIXEL_MONO_INVERTED
#define SYSTEM_UI_THEME_PIXEL_MONO_INVERTED 0
#endif

#if SYSTEM_UI_THEME_PIXEL_MONO_INVERTED
#define SYSTEM_UI_COLOR_BG 0xf2f4f8
#define SYSTEM_UI_COLOR_SURFACE 0xe0e4ea
#define SYSTEM_UI_COLOR_PANEL 0xd0d6df
#define SYSTEM_UI_COLOR_LINE 0x687080
#define SYSTEM_UI_COLOR_FAINT 0x9aa2b0
#define SYSTEM_UI_COLOR_TEXT 0x0d0f14
#define SYSTEM_UI_COLOR_MUTED 0x3c4350
#define SYSTEM_UI_COLOR_BUTTON_BG 0x0d0f14
#define SYSTEM_UI_COLOR_BUTTON_TEXT 0xf2f4f8
#else
#define SYSTEM_UI_COLOR_BG 0x0d0f14
#define SYSTEM_UI_COLOR_SURFACE 0x161a24
#define SYSTEM_UI_COLOR_PANEL 0x1f2531
#define SYSTEM_UI_COLOR_LINE 0x3a4250
#define SYSTEM_UI_COLOR_FAINT 0x707888
#define SYSTEM_UI_COLOR_TEXT 0xf2f4f8
#define SYSTEM_UI_COLOR_MUTED 0x9aa2b0
#define SYSTEM_UI_COLOR_BUTTON_BG 0xf2f4f8
#define SYSTEM_UI_COLOR_BUTTON_TEXT 0x0d0f14
#endif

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

typedef struct system_ui_launcher_app_t {
    char id[SYSTEM_UI_LAUNCHER_ID_LEN];
    char title[SYSTEM_UI_LAUNCHER_TITLE_LEN];
    char action[SYSTEM_UI_PATH_MAX];
    char icon_path[SYSTEM_UI_PATH_MAX];
    char args_json[SYSTEM_UI_LAUNCHER_ARGS_LEN];
    lv_obj_t *title_label;
    lv_image_dsc_t icon_dsc;
    uint8_t *icon_data;
    size_t icon_data_size;
    uint16_t icon_side;
    int order;
    struct system_ui_launcher_app_t *next;
} system_ui_launcher_app_t;

typedef struct {
    uint8_t rows;
    uint8_t cols;
} system_ui_launcher_layout_t;

typedef enum {
    SYSTEM_UI_WORK_EVENT_STOP = 0,
    SYSTEM_UI_WORK_EVENT_LAUNCHER_SELECT,
    SYSTEM_UI_WORK_EVENT_NETWORK_STATUS,
    SYSTEM_UI_WORK_EVENT_NEXT_THEME,
} system_ui_work_event_type_t;

#define SYSTEM_UI_WIFI_SSID_CAPACITY 33
#define SYSTEM_UI_WIFI_PASSWORD_CAPACITY 64
#define SYSTEM_UI_IPV4_CAPACITY 16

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
    char id[SYSTEM_UI_LAUNCHER_ID_LEN];
    char title[SYSTEM_UI_LAUNCHER_TITLE_LEN];
    char action[SYSTEM_UI_PATH_MAX];
    char args_json[SYSTEM_UI_LAUNCHER_ARGS_LEN];
} system_ui_launcher_request_t;

/* Kept small: work events are built on caller stacks, including the system event task. */
typedef struct {
    system_ui_work_event_type_t type;
    uint32_t generation;
    union {
        system_ui_network_snapshot_t network_status;
    };
} system_ui_work_event_t;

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

#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
typedef struct system_ui_home_lobster_t *system_ui_home_lobster_handle_t;

typedef struct {
    lv_obj_t *caption;
    lv_timer_t *timer;
    lobster_playback_t playback;
    size_t caption_subagents;
} system_ui_home_activity_t;
#endif

#define SYSTEM_UI_WIFI_QR_CAPACITY (sizeof("WIFI:T:nopass;S:;P:;;") + \
                                    2 * (SYSTEM_UI_WIFI_SSID_CAPACITY + SYSTEM_UI_WIFI_PASSWORD_CAPACITY - 2))

typedef struct {
    lv_obj_t *content;
    lv_obj_t *qr;
    lv_obj_t *name;
    lv_obj_t *address;
    int32_t qr_side;
    char wifi_qr_payload[SYSTEM_UI_WIFI_QR_CAPACITY];
} system_ui_home_network_t;

typedef struct {
    lv_obj_t *home_screen;
    lv_obj_t *home_tile;
    lv_obj_t *tileview;
    lv_obj_t *launcher_first_tile;
    lv_obj_t *status_label;
    lv_obj_t *time_label;
    lv_obj_t *date_label;
    lv_timer_t *home_clock_timer;
    system_ui_home_theme_t home_theme;
    esp_err_t home_package_error; // A dropped package cannot recover from a renderer-only rebuild.
    _Atomic(esp_err_t) home_theme_error; // Read by the settings manager without taking the display lock.
    system_ui_home_network_t home_network;
    bool touch_available;
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    system_ui_home_activity_t home_activity;
    system_ui_home_lobster_handle_t home_lobster;
    system_ui_agent_activity_cb_t get_agent_activity;
    void *agent_activity_ctx;
#endif
    _Atomic bool scene_supported; // Settings validation must not take the display lock.
    system_ui_theme_request_cb_t request_theme;
    void *theme_ctx;
    char theme_cursor[SYSTEM_UI_THEME_ID_CAPACITY]; // Last requested ID until a theme applies, under the display lock.
    uint8_t theme_notice_ticks;
    system_ui_launcher_select_cb_t launcher_select_cb;
    void *launcher_select_user_ctx;
    /* Latest launcher tap, guarded by callback_mutex; a newer tap replaces an unhandled one. */
    system_ui_launcher_request_t launcher_request;
    bool launcher_request_pending;
    system_ui_launcher_layout_t launcher_layout;
    system_ui_launcher_app_t *launcher_apps;
    lv_image_dsc_t launcher_default_icon_dsc;
    uint8_t *launcher_default_icon_data;
    size_t launcher_default_icon_data_size;
    size_t launcher_app_count;
    size_t launcher_page_count;
    lv_font_t *font;
    lv_font_t *clock_font;
    lv_font_t *launcher_font;
    claw_utils_font_t font_asset;
    system_ui_language_t language;
    uint32_t width;
    uint32_t height;
    SemaphoreHandle_t callback_mutex;
    QueueHandle_t event_queue;
    _Atomic(TaskHandle_t) event_task;
    display_service_session_handle_t display_session;
    _Atomic(uint32_t) generation;
    atomic_bool started;
    atomic_bool event_task_stop;
    atomic_uint event_senders; // Count queue borrowers before checking the stop gate.
    bool home_reload_pending;
    system_ui_network_snapshot_t network;
    char font_path[SYSTEM_UI_PATH_MAX];
} system_ui_state_t;

extern system_ui_state_t s_ui;

static inline void system_ui_apply_font(lv_obj_t *obj)
{
    if (obj && s_ui.font) {
        lv_obj_set_style_text_font(obj, s_ui.font, 0);
    }
}

static inline void system_ui_apply_clock_font(lv_obj_t *obj)
{
    if (obj && s_ui.clock_font) {
        lv_obj_set_style_text_font(obj, s_ui.clock_font, 0);
    } else {
        system_ui_apply_font(obj);
    }
}

static inline void system_ui_apply_launcher_font(lv_obj_t *obj)
{
    if (obj && s_ui.launcher_font) {
        lv_obj_set_style_text_font(obj, s_ui.launcher_font, 0);
    } else {
        system_ui_apply_font(obj);
    }
}

static inline bool system_ui_has_ipv4_address(const char *ip)
{
    return ip[0] && strcmp(ip, "0.0.0.0") != 0;
}

static inline bool system_ui_use_zh_caption(void)
{
    return s_ui.language == SYSTEM_UI_LANGUAGE_ZH_CN && s_ui.font != NULL;
}

static inline const char *system_ui_caption(const char *zh, const char *en)
{
    return system_ui_use_zh_caption() ? zh : en;
}

static inline bool system_ui_theme_id_is_clock_default(const char *theme_id)
{
    return strcmp(theme_id, SYSTEM_UI_THEME_ID_CLOCK) == 0 ||
           strcmp(theme_id, SYSTEM_UI_THEME_ID_CLASSIC) == 0;
}

esp_err_t system_ui_create_home_locked(void);
void system_ui_home_update_locked(void);
void system_ui_home_sync_visibility_locked(void);
void system_ui_delete_home_locked(void);
void system_ui_load_screen_locked(lv_obj_t *screen);
esp_err_t system_ui_home_network_create_locked(int32_t top, int32_t bottom, int32_t pad);
void system_ui_home_network_update_locked(void);
void system_ui_home_network_open_locked(void);
void system_ui_home_network_close_locked(void);
bool system_ui_home_network_is_open_locked(void);
void system_ui_home_content_sync_locked(void);
esp_err_t system_ui_home_commit_theme_locked(system_ui_theme_change_handle_t change);
void system_ui_apply_language_locked(system_ui_language_t language);
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
esp_err_t system_ui_scene_append_themes(system_ui_theme_info_t **items, size_t *count);
esp_err_t system_ui_scene_load(const char *id, uint32_t width, uint32_t height, system_ui_home_theme_t *out);
esp_err_t system_ui_scene_create_locked(const system_ui_home_layout_t *layout);
esp_err_t system_ui_scene_apply_locked(const system_ui_home_layout_t *layout, system_ui_home_theme_t *theme, bool startup);
void system_ui_scene_style_caption_locked(const system_ui_home_layout_t *layout, const lv_font_t *font, lv_color_t color, bool scene);
bool system_ui_scene_set_hidden_locked(bool card);
void system_ui_scene_delete_locked(void);
void system_ui_home_activity_set_visible_locked(bool visible);
void system_ui_home_activity_refresh_language_locked(void);
esp_err_t system_ui_home_lobster_configure_locked(int32_t top, int32_t bottom, int32_t pad, const system_ui_home_theme_t *theme);
void system_ui_home_lobster_scroll_locked(bool moving);
void system_ui_home_lobster_set_hidden_locked(bool hidden);
void system_ui_home_lobster_render_locked(const lobster_playback_t *playback, int64_t now_us);
void system_ui_home_lobster_delete_locked(void);
#if CONFIG_APP_AGENT_EVENT_LOG
void system_ui_home_lobster_reset_sample_locked(void);
#endif
#endif

esp_err_t system_ui_launcher_load_locked(void);
esp_err_t system_ui_launcher_create_pages_locked(void);
void system_ui_launcher_apply_theme_locked(void);
void system_ui_launcher_delete_locked(void);

esp_err_t system_ui_vibration_init(void);
void system_ui_vibration_deinit(void);
void system_ui_add_click_feedback(lv_obj_t *obj);

void system_ui_create_font_locked(const char *font_path, uint32_t font_size);
void system_ui_destroy_font_locked(void);

esp_err_t system_ui_post_work_event(const system_ui_work_event_t *event, TickType_t wait_ticks);
esp_err_t system_ui_lock(void);
void system_ui_unlock(void);
esp_err_t system_ui_callback_lock(void);
void system_ui_callback_unlock(void);

esp_err_t system_ui_launcher_set_select_callback(system_ui_launcher_select_cb_t cb, void *user_ctx);
#ifdef __cplusplus
}
#endif
