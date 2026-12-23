/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_theme.h"
#include "system_ui_private.h"

#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

static const system_ui_theme_info_t builtins[] = {
    {.id = SYSTEM_UI_THEME_ID_CLASSIC, .name = "Classic"},
    {.id = SYSTEM_UI_THEME_ID_CLOCK, .name = "Clock"},
};

const system_ui_theme_info_t *system_ui_home_theme_info(const system_ui_home_theme_t *theme)
{
    if (theme->clock || theme->clock_fallback) {
        return &builtins[1];
    }
    return theme->background ? &theme->info : &builtins[0];
}

bool system_ui_home_supports_scenes(uint32_t width, uint32_t height)
{
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    return system_ui_short_side_from(width, height) >= SYSTEM_UI_HOME_MIN_PANEL_SIDE;
#else
    (void)width;
    (void)height;
    return false;
#endif
}

bool system_ui_theme_stem_valid(const char *name, size_t length)
{
    if (!length || length >= SYSTEM_UI_THEME_ID_CAPACITY) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (i && (c == '-' || c == '_'))) {
            continue;
        }
        return false;
    }
    return true;
}

bool system_ui_theme_id_valid(const char *id)
{
    return id && system_ui_theme_stem_valid(id, strnlen(id, SYSTEM_UI_THEME_ID_CAPACITY));
}

void system_ui_home_theme_release(system_ui_home_theme_t *theme)
{
    free(theme->background);
    theme->background = NULL;
    free(theme->head_attachment);
    theme->head_attachment = NULL;
    *theme = (system_ui_home_theme_t) {
        0
    };
}

esp_err_t system_ui_list_themes(system_ui_theme_info_t **out, size_t *count)
{
    if (!out || !count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    *count = 0;
    // Snapshot the live layout before scanning either filesystem outside the display lock.
    esp_err_t err = system_ui_lock();
    if (err != ESP_OK) {
        return err;
    }
    bool selectable = s_ui.started && s_ui.scene_supported;
    system_ui_unlock();
    size_t n = selectable ? sizeof(builtins) / sizeof(builtins[0]) : 1;
    system_ui_theme_info_t *items = malloc(n * sizeof(*items));
    if (!items) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(items, selectable ? builtins : &builtins[1], n * sizeof(*items));
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    if (selectable) {
        err = system_ui_scene_append_themes(&items, &n);
        if (err != ESP_OK) {
            free(items);
            items = NULL;
            return err;
        }
    }
#endif
    *out = items;
    *count = n;
    return ESP_OK;
}

esp_err_t system_ui_home_theme_load(const char *id, uint32_t width, uint32_t height, system_ui_home_theme_t *out)
{
    *out = (system_ui_home_theme_t) {
        0
    };
    if (!system_ui_theme_id_valid(id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!strcmp(id, SYSTEM_UI_THEME_ID_CLOCK)) {
        out->clock = true;
        return ESP_OK;
    }
    if (!system_ui_home_supports_scenes(width, height)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    if (!strcmp(id, SYSTEM_UI_THEME_ID_CLASSIC)) {
        return ESP_OK;
    }
    return system_ui_scene_load(id, width, height, out);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
