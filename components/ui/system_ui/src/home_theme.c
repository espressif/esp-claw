/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_theme.h"
#include "system_ui_private.h"

#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if defined(CONFIG_SYSTEM_UI_DEFAULT_THEME_ID)
#define SYSTEM_UI_CONFIGURED_DEFAULT_THEME_ID CONFIG_SYSTEM_UI_DEFAULT_THEME_ID
#else
#define SYSTEM_UI_CONFIGURED_DEFAULT_THEME_ID SYSTEM_UI_THEME_ID_CLASSIC
#endif

static const system_ui_theme_info_t s_builtins[] = {
    {.id = SYSTEM_UI_THEME_ID_CLASSIC, .name = "Classic"},
    {.id = SYSTEM_UI_THEME_ID_CLOCK, .name = "Clock"},
};

static const system_ui_palette_t s_classic_palette = {
    .backdrop = SYSTEM_UI_COLOR_CLASSIC_BG,
    .text = SYSTEM_UI_COLOR_TEXT,
    .muted = SYSTEM_UI_COLOR_MUTED,
    .surface = SYSTEM_UI_COLOR_SURFACE,
    .border = SYSTEM_UI_COLOR_BORDER,
};

static const system_ui_palette_t s_clock_palette = {
    .backdrop = SYSTEM_UI_COLOR_CLOCK_BG,
    .text = SYSTEM_UI_COLOR_TEXT,
    .muted = SYSTEM_UI_COLOR_MUTED,
    .surface = SYSTEM_UI_COLOR_SURFACE,
    .border = SYSTEM_UI_COLOR_BORDER,
};

void system_ui_home_theme_init_classic(system_ui_home_theme_t *theme)
{
    if (!theme) {
        return;
    }
    *theme = (system_ui_home_theme_t) {
        .kind = SYSTEM_UI_HOME_THEME_CLASSIC,
        .info = s_builtins[0],
        .palette = s_classic_palette,
    };
}

void system_ui_home_theme_init_clock(system_ui_home_theme_t *theme)
{
    if (!theme) {
        return;
    }
    *theme = (system_ui_home_theme_t) {
        .kind = SYSTEM_UI_HOME_THEME_CLOCK,
        .info = s_builtins[1],
        .palette = s_clock_palette,
    };
}

bool system_ui_home_theme_is_scene(const system_ui_home_theme_t *theme)
{
    return theme && !theme->clock_fallback && theme->kind == SYSTEM_UI_HOME_THEME_SCENE && theme->background != NULL;
}

system_ui_palette_t system_ui_home_theme_palette(const system_ui_home_theme_t *theme)
{
    if (!theme || theme->clock_fallback || theme->kind == SYSTEM_UI_HOME_THEME_CLOCK) {
        return s_clock_palette;
    }
    if (system_ui_home_theme_is_scene(theme)) {
        return theme->palette;
    }
    return s_classic_palette;
}

const system_ui_theme_info_t *system_ui_home_theme_info(const system_ui_home_theme_t *theme)
{
    if (!theme || theme->clock_fallback || theme->kind == SYSTEM_UI_HOME_THEME_CLOCK) {
        return &s_builtins[1];
    }
    return system_ui_home_theme_is_scene(theme) ? &theme->info : &s_builtins[0];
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

const char *system_ui_default_theme_id(void)
{
    return system_ui_theme_id_valid(SYSTEM_UI_CONFIGURED_DEFAULT_THEME_ID)
           ? SYSTEM_UI_CONFIGURED_DEFAULT_THEME_ID : SYSTEM_UI_THEME_ID_CLASSIC;
}

esp_err_t system_ui_resolve_theme_id(const char *configured, bool scene_supported, const char **out_id)
{
    if (!out_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!configured || !configured[0]) {
        *out_id = scene_supported ? system_ui_default_theme_id() : SYSTEM_UI_THEME_ID_CLOCK;
        return ESP_OK;
    }
    if (!system_ui_theme_id_valid(configured)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!scene_supported && strcmp(configured, SYSTEM_UI_THEME_ID_CLOCK) != 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    *out_id = configured;
    return ESP_OK;
}

void system_ui_home_theme_release(system_ui_home_theme_t *theme)
{
    if (!theme) {
        return;
    }
    free(theme->background);
    theme->background = NULL;
    free(theme->head_attachment);
    theme->head_attachment = NULL;
    free(theme->launcher_header);
    theme->launcher_header = NULL;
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
    bool selectable = false;
    esp_err_t err = system_ui_runtime_list_theme_capability(&selectable);
    if (err != ESP_OK) {
        return err;
    }
    size_t n = selectable ? sizeof(s_builtins) / sizeof(s_builtins[0]) : 1;
    system_ui_theme_info_t *items = malloc(n * sizeof(*items));
    if (!items) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(items, selectable ? s_builtins : &s_builtins[1], n * sizeof(*items));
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
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (system_ui_home_theme_t) {
        0
    };
    if (!system_ui_theme_id_valid(id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!strcmp(id, SYSTEM_UI_THEME_ID_CLOCK)) {
        system_ui_home_theme_init_clock(out);
        return ESP_OK;
    }
    if (!system_ui_home_supports_scenes(width, height)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    if (!strcmp(id, SYSTEM_UI_THEME_ID_CLASSIC)) {
        system_ui_home_theme_init_classic(out);
        return ESP_OK;
    }
    return system_ui_scene_load(id, width, height, out);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
