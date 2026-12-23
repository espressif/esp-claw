/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "system_ui_types.h"

#define SYSTEM_UI_HOME_MIN_PANEL_SIDE 240

// The home owns decoded pixels across launcher rebuilds. A zeroed theme is classic.
typedef struct {
    system_ui_theme_info_t info;
    bool clock;
    bool clock_fallback; // Preserve the requested layout so a rebuild can retry it.
    uint32_t backdrop;
    uint32_t text;
    uint32_t muted;
    uint16_t background_width;
    uint16_t background_height;
    uint16_t *background;
    uint8_t *head_attachment;
} system_ui_home_theme_t;

bool system_ui_home_supports_scenes(uint32_t width, uint32_t height);
bool system_ui_theme_stem_valid(const char *name, size_t length);
bool system_ui_theme_id_valid(const char *id);
const system_ui_theme_info_t *system_ui_home_theme_info(const system_ui_home_theme_t *theme);
esp_err_t system_ui_home_theme_load(const char *id, uint32_t width, uint32_t height, system_ui_home_theme_t *out);
void system_ui_home_theme_release(system_ui_home_theme_t *theme);
