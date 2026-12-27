/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "system_ui_types.h"

#define SYSTEM_UI_HOME_MIN_PANEL_SIDE 240
#define SYSTEM_UI_LAUNCHER_HEADER_WIDTH 240
#define SYSTEM_UI_LAUNCHER_HEADER_HEIGHT 24
#define SYSTEM_UI_LAUNCHER_HEADER_BYTES (SYSTEM_UI_LAUNCHER_HEADER_WIDTH * SYSTEM_UI_LAUNCHER_HEADER_HEIGHT * (sizeof(uint16_t) + sizeof(uint8_t)))

#define SYSTEM_UI_COLOR_CLOCK_BG   0x0d0f14U
#define SYSTEM_UI_COLOR_CLASSIC_BG 0x000000U
#define SYSTEM_UI_COLOR_TEXT       0xf2f4f8U
#define SYSTEM_UI_COLOR_MUTED      0x9aa2b0U
#define SYSTEM_UI_COLOR_SURFACE    0x161b22U
#define SYSTEM_UI_COLOR_BORDER     0x2a313cU

typedef struct {
    uint32_t backdrop;
    uint32_t text;
    uint32_t muted;
    uint32_t surface;
    uint32_t border;
} system_ui_palette_t;

typedef enum {
    SYSTEM_UI_HOME_THEME_CLASSIC = 0,
    SYSTEM_UI_HOME_THEME_CLOCK,
    SYSTEM_UI_HOME_THEME_SCENE,
} system_ui_home_theme_kind_t;

// The home owns decoded pixels across launcher rebuilds. A zeroed theme is classic.
typedef struct {
    system_ui_home_theme_kind_t kind;
    bool clock_fallback; // Preserve the requested layout so a rebuild can retry it.
    system_ui_theme_info_t info;
    system_ui_palette_t palette;
    uint16_t background_width;
    uint16_t background_height;
    uint16_t *background;
    uint8_t *head_attachment;
    uint16_t launcher_header_width;
    uint16_t launcher_header_height;
    uint8_t *launcher_header; // RGB565A8 buffer: width*height RGB565 followed by width*height alpha.
    bool hide_antennae;
} system_ui_home_theme_t;

bool system_ui_home_supports_scenes(uint32_t width, uint32_t height);
bool system_ui_theme_stem_valid(const char *name, size_t length);
bool system_ui_theme_id_valid(const char *id);
const char *system_ui_default_theme_id(void);
esp_err_t system_ui_resolve_theme_id(const char *configured, bool scene_supported, const char **out_id);
void system_ui_home_theme_init_classic(system_ui_home_theme_t *theme);
void system_ui_home_theme_init_clock(system_ui_home_theme_t *theme);
system_ui_palette_t system_ui_home_theme_palette(const system_ui_home_theme_t *theme);
bool system_ui_home_theme_is_scene(const system_ui_home_theme_t *theme);
const system_ui_theme_info_t *system_ui_home_theme_info(const system_ui_home_theme_t *theme);
esp_err_t system_ui_home_theme_load(const char *id, uint32_t width, uint32_t height, system_ui_home_theme_t *out);
void system_ui_home_theme_release(system_ui_home_theme_t *theme);
