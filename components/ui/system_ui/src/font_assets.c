/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "font_assets.h"

#include <stdio.h>

#include "claw_paths.h"
#include "esp_log.h"

#if LV_USE_TINY_TTF
/* Prefer DATA override, falling back to the SYSTEM image font. */
static esp_err_t acquire_ui_font(const char *path, claw_utils_font_t *out)
{
    if (path[0] == '/') {
        return claw_utils_font_acquire(path, out);
    }
    char vfs_path[SYSTEM_UI_PATH_MAX];
    esp_err_t err = claw_paths_join(CLAW_PATH_DATA, path, vfs_path, sizeof(vfs_path));
    if (err == ESP_OK) {
        err = claw_utils_font_acquire(vfs_path, out);
    }
    if (err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_STATE) {
        err = claw_paths_join(CLAW_PATH_SYSTEM, path, vfs_path, sizeof(vfs_path));
        if (err == ESP_OK) {
            err = claw_utils_font_acquire(vfs_path, out);
        }
    }
    return err;
}
#endif

void system_ui_fonts_init_locked(system_ui_fonts_t *fonts, uint32_t width, uint32_t height,
                                 const char *font_path, uint32_t font_size)
{
    if (!fonts) {
        return;
    }
    if (fonts->font || fonts->clock_font || fonts->launcher_font || fonts->asset.bytes) {
        system_ui_fonts_deinit_locked(fonts);
    }
#if LV_USE_TINY_TTF
    int written;
    claw_utils_font_t asset = {0};

    if (!font_path || !font_path[0]) {
        font_path = SYSTEM_UI_DEFAULT_FONT_PATH;
    }
    if (font_size == 0) {
        font_size = SYSTEM_UI_DEFAULT_FONT_SIZE;
    }

    written = snprintf(fonts->path, sizeof(fonts->path), "%s", font_path);
    if (written <= 0 || (size_t)written >= sizeof(fonts->path)) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui font path too long");
        return;
    }

    if (acquire_ui_font(fonts->path, &asset) != ESP_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui font data load failed: %s", fonts->path);
        return;
    }

    fonts->font = lv_tiny_ttf_create_data_ex(asset.bytes,
                                             asset.size,
                                             font_size,
                                             LV_FONT_KERNING_NORMAL,
                                             LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!fonts->font) {
        claw_utils_font_release(&asset);
        ESP_LOGW(SYSTEM_UI_TAG, "ui font load failed: %s", fonts->path);
        return;
    }
    uint32_t clock_font_size = (uint32_t)system_ui_clamp_i32(system_ui_short_side_from(width, height) * 22 / 100, 48, SYSTEM_UI_CLOCK_FONT_SIZE);
    fonts->clock_font = lv_tiny_ttf_create_data_ex(asset.bytes,
                                                   asset.size,
                                                   clock_font_size,
                                                   LV_FONT_KERNING_NORMAL,
                                                   LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!fonts->clock_font) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui clock font load failed: %s", fonts->path);
    }
    uint32_t launcher_font_size = (uint32_t)system_ui_clamp_i32(system_ui_short_side_from(width, height) / 16, 14, 20);
    fonts->launcher_font = lv_tiny_ttf_create_data_ex(asset.bytes,
                                                      asset.size,
                                                      launcher_font_size,
                                                      LV_FONT_KERNING_NORMAL,
                                                      LV_TINY_TTF_CACHE_GLYPH_CNT);
    if (!fonts->launcher_font) {
        ESP_LOGW(SYSTEM_UI_TAG, "ui launcher font load failed: %s", fonts->path);
    }
    fonts->asset = asset;
    if (lv_display_get_default() != NULL) {
        lv_obj_set_style_text_font(lv_layer_top(), fonts->font, 0);
    }
    ESP_LOGI(SYSTEM_UI_TAG, "ui font loaded: %s, size=%lu",
             fonts->path, (unsigned long)font_size);
#else
    (void)width;
    (void)height;
    (void)font_path;
    (void)font_size;
    ESP_LOGW(SYSTEM_UI_TAG, "ui font disabled: LVGL tiny_ttf file support is off");
#endif
}

void system_ui_fonts_deinit_locked(system_ui_fonts_t *fonts)
{
    if (!fonts) {
        return;
    }
    /* Clear the top-layer font override before destroying the font object to prevent UAF. */
    if (fonts->font && lv_display_get_default() != NULL) {
        lv_obj_remove_local_style_prop(lv_layer_top(), LV_STYLE_TEXT_FONT, 0);
    }
#if LV_USE_TINY_TTF
    if (fonts->launcher_font) {
        lv_tiny_ttf_destroy(fonts->launcher_font);
        fonts->launcher_font = NULL;
    }
    if (fonts->clock_font) {
        lv_tiny_ttf_destroy(fonts->clock_font);
        fonts->clock_font = NULL;
    }
    if (fonts->font) {
        lv_tiny_ttf_destroy(fonts->font);
        fonts->font = NULL;
    }
#endif
    claw_utils_font_release(&fonts->asset);
    fonts->path[0] = '\0';
}

void system_ui_fonts_release_detached(system_ui_fonts_t *fonts)
{
    if (!fonts) {
        return;
    }
    claw_utils_font_release(&fonts->asset);
    memset(fonts, 0, sizeof(*fonts));
}

const lv_font_t *system_ui_fonts_body(const system_ui_fonts_t *fonts, bool small)
{
    if (fonts) {
        if (small && fonts->launcher_font) {
            return fonts->launcher_font;
        }
        if (fonts->font) {
            return fonts->font;
        }
    }
    return lv_font_get_default();
}

const lv_font_t *system_ui_fonts_clock(const system_ui_fonts_t *fonts)
{
    if (fonts && fonts->clock_font) {
        return fonts->clock_font;
    }
    return system_ui_fonts_body(fonts, false);
}

const lv_font_t *system_ui_fonts_launcher(const system_ui_fonts_t *fonts)
{
    if (fonts && fonts->launcher_font) {
        return fonts->launcher_font;
    }
    return system_ui_fonts_body(fonts, false);
}

bool system_ui_fonts_has_cjk(const system_ui_fonts_t *fonts)
{
    return fonts && fonts->font != NULL;
}
