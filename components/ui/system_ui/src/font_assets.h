/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "claw_utils_font.h"
#include "lvgl.h"
#include "system_ui_private.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    lv_font_t *font;
    lv_font_t *clock_font;
    lv_font_t *launcher_font;
    claw_utils_font_t asset;
    char path[SYSTEM_UI_PATH_MAX];
} system_ui_fonts_t;

void system_ui_fonts_init_locked(system_ui_fonts_t *fonts, uint32_t width, uint32_t height,
                                 const char *font_path, uint32_t font_size);
void system_ui_fonts_deinit_locked(system_ui_fonts_t *fonts);
void system_ui_fonts_release_detached(system_ui_fonts_t *fonts);
const lv_font_t *system_ui_fonts_body(const system_ui_fonts_t *fonts, bool small);
const lv_font_t *system_ui_fonts_clock(const system_ui_fonts_t *fonts);
const lv_font_t *system_ui_fonts_launcher(const system_ui_fonts_t *fonts);
bool system_ui_fonts_has_cjk(const system_ui_fonts_t *fonts);

static inline void system_ui_apply_font(const system_ui_fonts_t *fonts, lv_obj_t *obj)
{
    if (obj && fonts && fonts->font) {
        lv_obj_set_style_text_font(obj, fonts->font, 0);
    }
}

static inline void system_ui_apply_launcher_font(const system_ui_fonts_t *fonts, lv_obj_t *obj)
{
    if (!obj) {
        return;
    }
    const lv_font_t *font = system_ui_fonts_launcher(fonts);
    if (font) {
        lv_obj_set_style_text_font(obj, font, 0);
    }
}

#ifdef __cplusplus
}
#endif
