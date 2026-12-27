/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "home_theme.h"
#include "lvgl.h"
#include "system_ui_private.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYSTEM_UI_WIFI_QR_CAPACITY (sizeof("WIFI:T:nopass;S:;P:;;") + \
                                    2 * (SYSTEM_UI_WIFI_SSID_CAPACITY + SYSTEM_UI_WIFI_PASSWORD_CAPACITY - 2))

typedef struct {
    lv_obj_t *qr;
    lv_obj_t *name;
    lv_obj_t *address;
    int32_t qr_side;
    bool available;
    char wifi_qr_payload[SYSTEM_UI_WIFI_QR_CAPACITY];
} system_ui_home_network_t;

bool system_ui_home_network_configure(system_ui_home_network_t *view,
                                      uint32_t width,
                                      uint32_t height,
                                      int32_t top,
                                      int32_t bottom,
                                      int32_t pad,
                                      const lv_font_t *font);
esp_err_t system_ui_home_network_open_locked(system_ui_home_network_t *view,
                                             lv_obj_t *host,
                                             const system_ui_palette_t *palette,
                                             const system_ui_network_snapshot_t *network,
                                             const lv_font_t *font,
                                             bool use_zh);
void system_ui_home_network_update_locked(system_ui_home_network_t *view,
                                          const system_ui_network_snapshot_t *network,
                                          bool use_zh);
void system_ui_home_network_apply_palette_locked(system_ui_home_network_t *view,
                                                 const system_ui_palette_t *palette);
void system_ui_home_network_close_locked(system_ui_home_network_t *view, lv_obj_t *host);
bool system_ui_home_network_is_open(const system_ui_home_network_t *view);

#ifdef __cplusplus
}
#endif
