/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <stdio.h>

#include "esp_log.h"

void system_ui_create_font_locked(const char *font_path, uint32_t font_size)
{
#if LV_USE_TINY_TTF
    int written;
    claw_utils_font_t asset = {0};

    if (!font_path || !font_path[0]) {
        font_path = SYSTEM_UI_DEFAULT_FONT_PATH;
    }
    if (font_size == 0) {
        font_size = SYSTEM_UI_DEFAULT_FONT_SIZE;
    }

    written = snprintf(s_ui.font_path, sizeof(s_ui.font_path), "%s", font_path);
    if (written <= 0 || (size_t)written >= sizeof(s_ui.font_path)) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui font path too long");
        return;
    }

    if (claw_utils_font_acquire(s_ui.font_path, CLAW_FONT_DATA_FIRST, &asset) != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui font data load failed: %s", s_ui.font_path);
        return;
    }

    s_ui.font = lv_tiny_ttf_create_data_ex(asset.bytes,
                                           asset.size,
                                           font_size,
                                           LV_FONT_KERNING_NORMAL,
                                           LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!s_ui.font) {
        claw_utils_font_release(&asset);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font load failed: %s", s_ui.font_path);
        return;
    }
    uint32_t clock_font_size = (uint32_t)system_ui_clamp_i32(system_ui_short_side_from(s_ui.width, s_ui.height) * 22 / 100, 48, SYSTEM_UI_CLOCK_FONT_SIZE);
    s_ui.clock_font = lv_tiny_ttf_create_data_ex(asset.bytes,
                                                 asset.size,
                                                 clock_font_size,
                                                 LV_FONT_KERNING_NORMAL,
                                                 LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!s_ui.clock_font) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui clock font load failed: %s", s_ui.font_path);
    }
    uint32_t launcher_font_size = (uint32_t)system_ui_clamp_i32(system_ui_short_side_from(s_ui.width, s_ui.height) / 16, 14, 20);
    s_ui.launcher_font = lv_tiny_ttf_create_data_ex(asset.bytes,
                                                    asset.size,
                                                    launcher_font_size,
                                                    LV_FONT_KERNING_NORMAL,
                                                    LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!s_ui.launcher_font) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui launcher font load failed: %s", s_ui.font_path);
    }
    s_ui.font_asset = asset;
    lv_obj_set_style_text_font(lv_layer_top(), s_ui.font, 0);
    ESP_LOGI(SYSTEM_UI_TAG, "ui font loaded: %s, size=%lu",
             s_ui.font_path, (unsigned long)font_size);
#else
    (void)font_path;
    (void)font_size;
    ESP_LOGW(SYSTEM_UI_TAG, "ui font disabled: LVGL tiny_ttf file support is off");
#endif
}

void system_ui_destroy_font_locked(void)
{
    /* Clear the top-layer font override before destroying the font object to prevent UAF. */
    if (s_ui.font && lv_display_get_default() != NULL) {
        lv_obj_remove_local_style_prop(lv_layer_top(), LV_STYLE_TEXT_FONT, 0);
    }
#if LV_USE_TINY_TTF
    if (s_ui.launcher_font) {
        lv_tiny_ttf_destroy(s_ui.launcher_font);
        s_ui.launcher_font = NULL;
    }
    if (s_ui.clock_font) {
        lv_tiny_ttf_destroy(s_ui.clock_font);
        s_ui.clock_font = NULL;
    }
    if (s_ui.font) {
        lv_tiny_ttf_destroy(s_ui.font);
        s_ui.font = NULL;
    }
#endif
    claw_utils_font_release(&s_ui.font_asset);
    s_ui.font_path[0] = '\0';
}
