/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "launcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "app_registry.h"
#include "esp_check.h"
#include "esp_log.h"
#include "launcher_icon.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "vibration_feedback.h"

#define SYSTEM_UI_LAUNCHER_MAX_ROWS 4
#define SYSTEM_UI_LAUNCHER_MAX_COLS 5
#define SYSTEM_UI_LAUNCHER_MIN_CELL_WIDTH 80
#define SYSTEM_UI_LAUNCHER_MAX_CELL_WIDTH 120
#define SYSTEM_UI_LAUNCHER_MAX_ICON_FILE_SIZE (32 * 1024)
#define SYSTEM_UI_LAUNCHER_TITLE_PAD_X 2
#define SYSTEM_UI_LAUNCHER_ICON_PRESSED_OPA LV_OPA_50
#define SYSTEM_UI_LAUNCHER_ICON_RADIUS_DIV 5
#define SYSTEM_UI_LAUNCHER_ICON_MIN_RADIUS 10
#define SYSTEM_UI_LAUNCHER_ICON_MAX_RADIUS 20
#define SYSTEM_UI_LAUNCHER_TITLE_BG_OPA LV_OPA_60
#define SYSTEM_UI_LAUNCHER_TITLE_RADIUS 8
#define SYSTEM_UI_LAUNCHER_HEADER_SNAP_MAX_SCALE 288U /* 1.125x in LV_SCALE_NONE (256) units */

static const int32_t s_launcher_min_icon_side = 48;
static const int32_t s_launcher_max_icon_side = 96;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t cell_w;
    int32_t tile_h;
    int32_t icon;
    int32_t rows;
    int32_t cols;
    int32_t gap;
    int32_t title_h;
    int32_t icon_title_gap;
} system_ui_launcher_grid_t;

typedef struct {
    system_ui_launcher_t *launcher;
    system_ui_launcher_app_t *app;
} system_ui_launcher_card_ctx_t;

static int32_t launcher_scene_header_y(int32_t height)
{
    return system_ui_clamp_i32(height / 20, 8, 40);
}

static int32_t launcher_grid_top(int32_t width, int32_t height, const lv_font_t *label_font, int32_t *out_line_h)
{
    int32_t short_side = system_ui_min_i32(width, height);
    int32_t margin = system_ui_clamp_i32(short_side / 15, 14, 30);
    int32_t header_h = system_ui_clamp_i32(short_side / 9, 28, 44);
    const lv_font_t *font = label_font ? label_font : lv_font_get_default();
    int32_t line_h = lv_font_get_line_height(font);
    if (out_line_h) {
        *out_line_h = line_h;
    }
    return system_ui_max_i32(header_h + margin / 3, launcher_scene_header_y(height) + line_h);
}

system_ui_launcher_header_layout_t system_ui_launcher_compute_header_layout(
    int32_t width, int32_t height, const lv_font_t *label_font, bool scene)
{
    int32_t short_side = system_ui_min_i32(width, height);
    int32_t margin = system_ui_clamp_i32(short_side / 15, 14, 30);
    int32_t header_pad = scene ? short_side / 8 : system_ui_clamp_i32(short_side / 16, 14, 30);
    int32_t header_y = scene ? launcher_scene_header_y(height) : system_ui_clamp_i32(short_side / 28, 8, 16);
    int32_t line_h = 0;
    int32_t grid_top = launcher_grid_top(width, height, label_font, &line_h);

    // Reserve space for two-digit page counts (e.g. "10/16") and fallback fonts.
    int32_t page_reserved = header_pad + system_ui_max_i32(line_h * 3, 52) + 8;
    int32_t avail_left = margin;
    int32_t avail_right = width - page_reserved;
    int32_t max_w = system_ui_max_i32(1, avail_right - avail_left);
    int32_t max_h = system_ui_max_i32(1, grid_top - 4);
    uint32_t scale_w = (uint32_t)max_w * LV_SCALE_NONE / SYSTEM_UI_LAUNCHER_HEADER_WIDTH;
    uint32_t scale_h = (uint32_t)max_h * LV_SCALE_NONE / SYSTEM_UI_LAUNCHER_HEADER_HEIGHT;
    uint32_t scale = scale_w < scale_h ? scale_w : scale_h;
    if (scale == 0) {
        scale = 1;
    }
    // Snap small upscales near 1:1 to native size to avoid per-frame software resampling.
    if (scale > LV_SCALE_NONE && scale <= SYSTEM_UI_LAUNCHER_HEADER_SNAP_MAX_SCALE) {
        scale = LV_SCALE_NONE;
    }
    int32_t scaled_w = (int32_t)((uint32_t)SYSTEM_UI_LAUNCHER_HEADER_WIDTH * scale / LV_SCALE_NONE);
    int32_t scaled_h = (int32_t)((uint32_t)SYSTEM_UI_LAUNCHER_HEADER_HEIGHT * scale / LV_SCALE_NONE);
    int32_t x = system_ui_clamp_i32((width - scaled_w) / 2, avail_left,
                                    system_ui_max_i32(avail_left, avail_right - scaled_w));
    int32_t y = system_ui_clamp_i32(header_y + (line_h - scaled_h) / 2, 0,
                                    system_ui_max_i32(0, max_h - scaled_h));
    return (system_ui_launcher_header_layout_t) {
        .x = x,
        .y = y,
        .scale = scale,
        .scaled_w = scaled_w,
        .scaled_h = scaled_h,
        .header_pad = header_pad,
        .header_y = header_y,
        .grid_top = grid_top,
    };
}

static system_ui_launcher_grid_t launcher_compute_grid(int32_t width, int32_t height, const lv_font_t *label_font)
{
    int32_t short_side = system_ui_min_i32(width, height);
    int32_t margin = system_ui_clamp_i32(short_side / 15, 14, 30);
    int32_t gap = system_ui_clamp_i32(short_side / 22, 10, 20);
    int32_t line_h = 0;
    int32_t grid_top = launcher_grid_top(width, height, label_font, &line_h);
    int32_t title_h = system_ui_clamp_i32(line_h + 4, 20, 32);
    int32_t icon_title_gap = system_ui_clamp_i32(short_side / 44, 5, 8);
    int32_t grid_bottom = height - margin;
    int32_t grid_h = system_ui_max_i32(1, grid_bottom - grid_top);
    int32_t grid_w = system_ui_max_i32(1, width - margin * 2);
    // Use the same text and spacing budget for pagination and card placement.
    int32_t target_w = system_ui_clamp_i32(short_side / 4, SYSTEM_UI_LAUNCHER_MIN_CELL_WIDTH, SYSTEM_UI_LAUNCHER_MAX_CELL_WIDTH);
    int32_t target_icon = system_ui_clamp_i32(short_side / 7, s_launcher_min_icon_side, s_launcher_max_icon_side);
    int32_t cols = system_ui_clamp_i32((grid_w + gap) / (target_w + gap), 1, SYSTEM_UI_LAUNCHER_MAX_COLS);
    int32_t max_rows = system_ui_min_i32(SYSTEM_UI_LAUNCHER_MAX_ROWS, SYSTEM_UI_LAUNCHER_MAX_TILES / cols);
    int32_t rows = system_ui_clamp_i32((grid_h + gap) / (target_icon + title_h + icon_title_gap + gap), 1, max_rows);
    int32_t cell_w = (grid_w - gap * (cols - 1)) / cols;
    int32_t max_icon_h = (grid_h - gap * (rows - 1)) / rows - title_h - icon_title_gap;
    int32_t max_icon = system_ui_min_i32(cell_w, max_icon_h);
    int32_t icon = system_ui_clamp_i32(max_icon, 1, s_launcher_max_icon_side);

    int32_t tile_h = icon + icon_title_gap + title_h;
    int32_t used_h = tile_h * rows + gap * (rows - 1);
    int32_t grid_y = grid_top + (grid_h - used_h) / 2;
    if (grid_y < grid_top) {
        grid_y = grid_top;
    }

    return (system_ui_launcher_grid_t) {
        .x = margin,
        .y = grid_y,
        .cell_w = cell_w,
        .tile_h = tile_h,
        .icon = icon,
        .rows = rows,
        .cols = cols,
        .gap = gap,
        .title_h = title_h,
        .icon_title_gap = icon_title_gap,
    };
}

static size_t launcher_tiles_per_page(const system_ui_launcher_t *launcher)
{
    return (size_t)launcher->layout.rows * (size_t)launcher->layout.cols;
}

static void launcher_ensure_page_count(system_ui_launcher_t *launcher)
{
    size_t tiles_per_page = launcher_tiles_per_page(launcher);
    if (tiles_per_page > 0) {
        launcher->page_count = (launcher->app_count + tiles_per_page - 1) / tiles_per_page;
    }
}

static esp_err_t launcher_read_binary_file(const char *path, uint8_t **out, size_t *out_size)
{
    struct stat st;
    FILE *file = NULL;
    uint8_t *buf = NULL;
    size_t read_len;

    ESP_RETURN_ON_FALSE(path && out && out_size, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid binary read args");
    *out = NULL;
    *out_size = 0;

    if (stat(path, &st) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    ESP_RETURN_ON_FALSE(st.st_size > 0 && (size_t)st.st_size <= SYSTEM_UI_LAUNCHER_MAX_ICON_FILE_SIZE,
                        ESP_ERR_INVALID_SIZE, SYSTEM_UI_TAG, "invalid launcher icon size: %ld", (long)st.st_size);

    buf = malloc((size_t)st.st_size);
    ESP_RETURN_ON_FALSE(buf != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "alloc launcher icon failed");

    file = fopen(path, "rb");
    if (!file) {
        free(buf);
        buf = NULL;
        return ESP_FAIL;
    }
    read_len = fread(buf, 1, (size_t)st.st_size, file);
    fclose(file);
    if (read_len != (size_t)st.st_size) {
        free(buf);
        buf = NULL;
        return ESP_FAIL;
    }

    *out = buf;
    *out_size = read_len;
    return ESP_OK;
}

static bool launcher_action_is_valid(const char *action)
{
    return action && action[0] == '/' && !strstr(action, "..");
}

static bool launcher_icon_path_is_valid(const char *path)
{
    if (!path || path[0] != '/' || strstr(path, "..")) {
        return false;
    }
    size_t len = strlen(path);
    return (len > 4 && strcasecmp(path + len - 4, ".jpg") == 0) ||
           (len > 5 && strcasecmp(path + len - 5, ".jpeg") == 0);
}

static void launcher_unload_app_icon(system_ui_launcher_app_t *app)
{
    if (!app) {
        return;
    }
    if (app->icon_dsc.data) {
        lv_image_cache_drop(&app->icon_dsc);
    }
    free(app->icon_data);
    app->icon_data = NULL;
    app->icon_data_size = 0;
    app->icon_side = 0;
    app->icon_radius = 0;
    memset(&app->icon_dsc, 0, sizeof(app->icon_dsc));
}

static void launcher_free_app_list(system_ui_launcher_t *launcher)
{
    system_ui_launcher_app_t *app = launcher->apps;
    while (app) {
        system_ui_launcher_app_t *next = app->next;
        launcher_unload_app_icon(app);
        free(app);
        app = next;
    }
    launcher->apps = NULL;
    launcher->app_count = 0;
}

static void launcher_clear_header_dsc(system_ui_launcher_t *launcher)
{
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    if (launcher->header_dsc.data) {
        lv_image_cache_drop(&launcher->header_dsc);
        launcher->header_dsc = (lv_image_dsc_t) {
            0
        };
    }
    free(launcher->header_scaled_data);
    launcher->header_scaled_data = NULL;
#else
    (void)launcher;
#endif
}

static esp_err_t launcher_load_icon_file(const char *path, uint16_t target_side, uint16_t corner_radius,
                                         lv_image_dsc_t *out_dsc, uint8_t **out_data, size_t *out_data_size)
{
    uint8_t *file_data = NULL;
    size_t file_data_size = 0;
    uint8_t *pixels = NULL;
    size_t pixels_size = 0;

    ESP_RETURN_ON_FALSE(path && target_side > 0 && out_dsc && out_data && out_data_size,
                        ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid icon file args");
    esp_err_t ret = launcher_read_binary_file(path, &file_data, &file_data_size);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = system_ui_launcher_decode_jpeg_icon(file_data, file_data_size, target_side, corner_radius, &pixels, &pixels_size);
    free(file_data);
    file_data = NULL;
    if (ret != ESP_OK) {
        return ret;
    }

    memset(out_dsc, 0, sizeof(*out_dsc));
    out_dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    out_dsc->header.cf = LV_COLOR_FORMAT_RGB565A8;
    out_dsc->header.flags = 0;
    out_dsc->header.w = target_side;
    out_dsc->header.h = target_side;
    out_dsc->header.stride = target_side * sizeof(uint16_t);
    out_dsc->data_size = pixels_size;
    out_dsc->data = pixels;
    *out_data = pixels;
    *out_data_size = pixels_size;
    return ESP_OK;
}

static esp_err_t launcher_load_app_icon(system_ui_launcher_app_t *app, int32_t target_side, uint16_t corner_radius)
{
    lv_image_dsc_t icon = {0};
    uint8_t *data = NULL;
    size_t data_size = 0;

    ESP_RETURN_ON_FALSE(app && target_side > 0 && target_side <= UINT16_MAX,
                        ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid launcher app icon args");
    if (!app->icon_path[0]) {
        return ESP_ERR_NOT_FOUND;
    }
    if (app->icon_data && app->icon_side == (uint16_t)target_side && app->icon_radius == corner_radius) {
        return ESP_OK;
    }
    esp_err_t ret = launcher_load_icon_file(app->icon_path, (uint16_t)target_side, corner_radius, &icon, &data, &data_size);
    if (ret != ESP_OK) {
        return ret;
    }
    launcher_unload_app_icon(app);
    app->icon_dsc = icon;
    app->icon_data = data;
    app->icon_data_size = data_size;
    app->icon_side = (uint16_t)target_side;
    app->icon_radius = corner_radius;
    return ESP_OK;
}

static int launcher_compare_app(const system_ui_launcher_app_t *a, const system_ui_launcher_app_t *b)
{
    if (a->order != b->order) {
        return a->order < b->order ? -1 : 1;
    }
    return strcmp(a->title, b->title);
}

static void launcher_insert_app_sorted(system_ui_launcher_t *launcher, system_ui_launcher_app_t *app)
{
    system_ui_launcher_app_t **cursor = &launcher->apps;
    while (*cursor && launcher_compare_app(*cursor, app) <= 0) {
        cursor = &(*cursor)->next;
    }
    app->next = *cursor;
    *cursor = app;
    launcher->app_count++;
}

static esp_err_t launcher_add_entry(const app_registry_entry_t *entry, void *user_ctx)
{
    system_ui_launcher_t *launcher = user_ctx;
    if (!entry || !entry->visible) {
        return ESP_OK;
    }
    const char *title = entry->display_name ? entry->display_name : entry->app_id;
    if (!entry->app_id || !entry->app_id[0] || !title || !title[0] || !entry->entry || !launcher_action_is_valid(entry->entry)) {
        ESP_LOGW(SYSTEM_UI_TAG, "skip invalid launcher entry: id=%s", entry && entry->app_id ? entry->app_id : "(null)");
        return ESP_OK;
    }
    if (entry->icon && !launcher_icon_path_is_valid(entry->icon)) {
        ESP_LOGW(SYSTEM_UI_TAG, "ignore invalid launcher icon: id=%s", entry->app_id);
    }

    system_ui_launcher_app_t *app = calloc(1, sizeof(*app));
    ESP_RETURN_ON_FALSE(app != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "alloc launcher app failed");

    if (strlcpy(app->id, entry->app_id, sizeof(app->id)) >= sizeof(app->id) ||
            strlcpy(app->title, title, sizeof(app->title)) >= sizeof(app->title) ||
            strlcpy(app->action, entry->entry, sizeof(app->action)) >= sizeof(app->action)) {
        ESP_LOGW(SYSTEM_UI_TAG, "skip launcher app with long fields: id=%s", entry->app_id);
        free(app);
        app = NULL;
        return ESP_OK;
    }
    app->order = entry->order;
    if (entry->args_json && strlcpy(app->args_json, entry->args_json, sizeof(app->args_json)) >= sizeof(app->args_json)) {
        ESP_LOGW(SYSTEM_UI_TAG, "skip launcher app with long args: id=%s", entry->app_id);
        free(app);
        app = NULL;
        return ESP_OK;
    }
    if (entry->icon && launcher_icon_path_is_valid(entry->icon)) {
        if (strlcpy(app->icon_path, entry->icon, sizeof(app->icon_path)) >= sizeof(app->icon_path)) {
            ESP_LOGW(SYSTEM_UI_TAG, "ignore long launcher icon path: id=%s", entry->app_id);
            app->icon_path[0] = '\0';
        }
    }

    launcher_insert_app_sorted(launcher, app);
    return ESP_OK;
}

esp_err_t system_ui_launcher_load_locked(system_ui_launcher_t *launcher,
                                         uint32_t width,
                                         uint32_t height,
                                         const system_ui_fonts_t *fonts)
{
    if (!launcher) {
        return ESP_ERR_INVALID_ARG;
    }
    system_ui_launcher_destroy_pages_locked(launcher);

    system_ui_launcher_grid_t grid = launcher_compute_grid((int32_t)width, (int32_t)height,
                                                           system_ui_fonts_launcher(fonts));
    launcher->layout.rows = (uint8_t)grid.rows;
    launcher->layout.cols = (uint8_t)grid.cols;

    // The registry owns the capacity limit; paginate all visible entries.
    esp_err_t ret = app_registry_foreach(launcher_add_entry, launcher);
    if (ret == ESP_ERR_INVALID_STATE) {
        ESP_LOGI(SYSTEM_UI_TAG, "launcher registry not ready");
        launcher_ensure_page_count(launcher);
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(ret, SYSTEM_UI_TAG, "load launcher entries failed");

    launcher_ensure_page_count(launcher);
    ESP_LOGI(SYSTEM_UI_TAG, "loaded %u launcher apps in %u pages",
             (unsigned)launcher->app_count, (unsigned)launcher->page_count);
    return ESP_OK;
}

static void launcher_card_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_DELETE) {
        system_ui_launcher_card_ctx_t *ctx = lv_event_get_user_data(event);
        free(ctx);
        return;
    }
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    system_ui_launcher_card_ctx_t *ctx = lv_event_get_user_data(event);
    if (ctx && ctx->launcher && ctx->launcher->on_tap && ctx->app) {
        ctx->launcher->on_tap(ctx->app, ctx->launcher->tap_ctx);
    }
}

static esp_err_t launcher_create_app_card(system_ui_launcher_t *launcher,
                                          lv_obj_t *tile,
                                          const system_ui_launcher_grid_t *grid,
                                          size_t slot_index,
                                          system_ui_launcher_app_t *app,
                                          const system_ui_fonts_t *fonts,
                                          const system_ui_palette_t *palette)
{
    size_t col = slot_index % (size_t)grid->cols;
    size_t row = slot_index / (size_t)grid->cols;
    int32_t x = grid->x + (int32_t)col * (grid->cell_w + grid->gap);
    int32_t y = grid->y + (int32_t)row * (grid->tile_h + grid->gap);
    int32_t icon_radius = system_ui_clamp_i32(grid->icon / SYSTEM_UI_LAUNCHER_ICON_RADIUS_DIV,
                                              SYSTEM_UI_LAUNCHER_ICON_MIN_RADIUS,
                                              SYSTEM_UI_LAUNCHER_ICON_MAX_RADIUS);

    const lv_image_dsc_t *icon = NULL;
    if (app->icon_path[0] && launcher_load_app_icon(app, grid->icon, (uint16_t)icon_radius) == ESP_OK) {
        icon = &app->icon_dsc;
    }

    lv_obj_t *card = lv_button_create(tile);
    ESP_RETURN_ON_FALSE(card != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher card failed");
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, grid->cell_w, grid->tile_h);
    lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(card, system_ui_color(palette->text), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(card, SYSTEM_UI_LAUNCHER_ICON_PRESSED_OPA, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_radius(card, icon_radius, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    system_ui_launcher_card_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        lv_obj_delete(card);
        return ESP_ERR_NO_MEM;
    }
    ctx->launcher = launcher;
    ctx->app = app;
    if (!lv_obj_add_event_cb(card, launcher_card_event_cb, LV_EVENT_CLICKED, ctx) ||
            !lv_obj_add_event_cb(card, launcher_card_event_cb, LV_EVENT_DELETE, ctx)) {
        lv_obj_remove_event_cb_with_user_data(card, launcher_card_event_cb, ctx);
        free(ctx);
        ctx = NULL;
        lv_obj_delete(card);
        return ESP_ERR_NO_MEM;
    }
    system_ui_add_click_feedback(card);

    app->card = card;
    app->icon_box = NULL;
    app->placeholder_label = NULL;

    if (icon) {
        // Pre-baked RGB565A8 icons carry rounded alpha and border, avoiding clip_corner layers and an icon_box container.
        lv_obj_t *image = lv_image_create(card);
        if (!image) {
            ESP_LOGE(SYSTEM_UI_TAG, "create launcher image failed");
            goto fail;
        }
        lv_image_set_src(image, icon);
        if (icon->header.w > 0 && icon->header.h > 0) {
            int32_t max_dim = system_ui_max_i32((int32_t)icon->header.w, (int32_t)icon->header.h);
            if (max_dim != grid->icon) {
                lv_image_set_scale(image, (uint32_t)(grid->icon * LV_SCALE_NONE / max_dim));
            }
        }
        lv_obj_align(image, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_t *icon_box = lv_obj_create(card);
        if (!icon_box) {
            ESP_LOGE(SYSTEM_UI_TAG, "create launcher icon box failed");
            goto fail;
        }
        lv_obj_set_size(icon_box, grid->icon, grid->icon);
        lv_obj_align(icon_box, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_radius(icon_box, icon_radius, 0);
        lv_obj_set_style_bg_color(icon_box, system_ui_color(palette->surface), 0);
        lv_obj_set_style_bg_opa(icon_box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(icon_box, system_ui_color(palette->border), 0);
        lv_obj_set_style_border_width(icon_box, 1, 0);
        lv_obj_set_style_pad_all(icon_box, 0, 0);
        lv_obj_clear_flag(icon_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        app->icon_box = icon_box;

        lv_obj_t *icon_label = lv_label_create(icon_box);
        if (!icon_label) {
            ESP_LOGE(SYSTEM_UI_TAG, "create launcher icon label failed");
            goto fail;
        }
        lv_label_set_text(icon_label, "APP");
        lv_obj_set_style_text_color(icon_label, system_ui_color(palette->muted), 0);
        lv_obj_set_style_text_align(icon_label, LV_TEXT_ALIGN_CENTER, 0);
        system_ui_apply_launcher_font(fonts, icon_label);
        lv_obj_remove_flag(icon_label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(icon_label);
        app->placeholder_label = icon_label;
    }

    lv_obj_t *label = lv_label_create(card);
    if (!label) {
        ESP_LOGE(SYSTEM_UI_TAG, "create launcher label failed");
        goto fail;
    }
    lv_label_set_text(label, app->title);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_size(label, grid->cell_w - SYSTEM_UI_LAUNCHER_TITLE_PAD_X * 2, grid->title_h);
    lv_obj_set_style_text_color(label, system_ui_color(palette->text), 0);
    lv_obj_set_style_bg_color(label, system_ui_color(palette->backdrop), 0);
    lv_obj_set_style_radius(label, SYSTEM_UI_LAUNCHER_TITLE_RADIUS, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_launcher_font(fonts, label);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, grid->icon + grid->icon_title_gap);
    app->title_label = label;
    return ESP_OK;

fail:
    lv_obj_delete(card);
    app->card = NULL;
    app->icon_box = NULL;
    app->placeholder_label = NULL;
    app->title_label = NULL;
    return ESP_ERR_NO_MEM;
}

static system_ui_launcher_app_t *launcher_app_at(const system_ui_launcher_t *launcher, size_t index)
{
    system_ui_launcher_app_t *app = launcher->apps;
    while (app && index > 0) {
        app = app->next;
        index--;
    }
    return app;
}

void system_ui_launcher_apply_theme_locked(system_ui_launcher_t *launcher,
                                           uint32_t width,
                                           uint32_t height,
                                           const system_ui_fonts_t *fonts,
                                           const system_ui_home_theme_t *theme)
{
    if (!launcher || !launcher->pages) {
        return;
    }
    bool scene = system_ui_home_theme_is_scene(theme);
    system_ui_palette_t palette = system_ui_home_theme_palette(theme);
    lv_color_t text = system_ui_color(palette.text);
    lv_color_t muted = system_ui_color(palette.muted);
    lv_color_t icon_bg = system_ui_color(palette.surface);
    lv_color_t icon_border = system_ui_color(palette.border);
    lv_color_t title_bg = system_ui_color(palette.backdrop);
    system_ui_launcher_header_layout_t decor_layout = system_ui_launcher_compute_header_layout(
                                                          (int32_t)width, (int32_t)height, system_ui_fonts_launcher(fonts), scene);

#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    // Drop the previous cached entry before rebinding header images to the new theme buffer.
    launcher_clear_header_dsc(launcher);
    const lv_image_dsc_t *header_src = NULL;
    uint32_t header_scale = LV_SCALE_NONE;
    if (scene && theme && theme->launcher_header) {
        if (decor_layout.scale != LV_SCALE_NONE && decor_layout.scaled_w > 0 && decor_layout.scaled_h > 0 &&
                decor_layout.scaled_w <= UINT16_MAX && decor_layout.scaled_h <= UINT16_MAX) {
            size_t scaled_bytes = 0;
            // Pre-scale once at theme commit so tile swipes draw the header 1:1 without software resampling.
            if (system_ui_launcher_scale_rgb565a8(theme->launcher_header,
                                                  SYSTEM_UI_LAUNCHER_HEADER_WIDTH,
                                                  SYSTEM_UI_LAUNCHER_HEADER_HEIGHT,
                                                  (uint16_t)decor_layout.scaled_w,
                                                  (uint16_t)decor_layout.scaled_h,
                                                  &launcher->header_scaled_data,
                                                  &scaled_bytes) == ESP_OK) {
                launcher->header_dsc = (lv_image_dsc_t) {
                    .header = {
                        .magic = LV_IMAGE_HEADER_MAGIC,
                        .cf = LV_COLOR_FORMAT_RGB565A8,
                        .w = (uint32_t)decor_layout.scaled_w,
                        .h = (uint32_t)decor_layout.scaled_h,
                        .stride = (uint32_t)decor_layout.scaled_w * sizeof(uint16_t),
                    },
                    .data = launcher->header_scaled_data,
                    .data_size = (uint32_t)scaled_bytes,
                };
                header_scale = LV_SCALE_NONE;
            }
        }
        if (!launcher->header_dsc.data) {
            launcher->header_dsc = (lv_image_dsc_t) {
                .header = {
                    .magic = LV_IMAGE_HEADER_MAGIC,
                    .cf = LV_COLOR_FORMAT_RGB565A8,
                    .w = SYSTEM_UI_LAUNCHER_HEADER_WIDTH,
                    .h = SYSTEM_UI_LAUNCHER_HEADER_HEIGHT,
                    .stride = SYSTEM_UI_LAUNCHER_HEADER_WIDTH * sizeof(uint16_t),
                },
                .data = theme->launcher_header,
                .data_size = SYSTEM_UI_LAUNCHER_HEADER_BYTES,
            };
            header_scale = decor_layout.scale;
        }
        header_src = &launcher->header_dsc;
    }
#endif

    // Repaint existing pages in place using explicit object references.
    for (size_t i = 0; i < launcher->page_count; ++i) {
        system_ui_launcher_page_t *page = &launcher->pages[i];
        if (!page->tile) {
            continue;
        }
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
        if (page->decor_image) {
            lv_image_set_src(page->decor_image, header_src);
            if (header_src) {
                lv_obj_set_pos(page->decor_image, decor_layout.x, decor_layout.y);
                lv_image_set_scale(page->decor_image, header_scale);
                lv_obj_remove_flag(page->decor_image, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_image_set_scale(page->decor_image, LV_SCALE_NONE);
                lv_obj_add_flag(page->decor_image, LV_OBJ_FLAG_HIDDEN);
            }
        }
#endif
        if (page->page_label) {
            lv_obj_set_style_text_color(page->page_label, muted, 0);
            lv_obj_align(page->page_label, LV_ALIGN_TOP_RIGHT, -decor_layout.header_pad, decor_layout.header_y);
        }
        lv_obj_invalidate(page->tile);
    }

    for (system_ui_launcher_app_t *app = launcher->apps; app; app = app->next) {
        if (app->card) {
            lv_obj_set_style_bg_color(app->card, text, LV_STATE_PRESSED);
        }
        if (app->icon_box) {
            lv_obj_set_style_bg_color(app->icon_box, icon_bg, 0);
            lv_obj_set_style_border_color(app->icon_box, icon_border, 0);
        }
        if (app->placeholder_label) {
            lv_obj_set_style_text_color(app->placeholder_label, muted, 0);
        }
        if (app->title_label) {
            lv_obj_set_style_text_color(app->title_label, text, 0);
            lv_obj_set_style_bg_color(app->title_label, title_bg, 0);
            lv_obj_set_style_bg_opa(app->title_label, scene ? SYSTEM_UI_LAUNCHER_TITLE_BG_OPA : LV_OPA_TRANSP, 0);
        }
    }
}

static esp_err_t launcher_create_page_locked(system_ui_launcher_t *launcher,
                                             lv_obj_t *tileview,
                                             size_t page_index,
                                             uint32_t width,
                                             uint32_t height,
                                             const system_ui_fonts_t *fonts,
                                             const system_ui_palette_t *palette)
{
    // Keep horizontal dragging bidirectional on boundary pages as well.
    lv_dir_t dir = LV_DIR_HOR;
    system_ui_launcher_page_t *page = &launcher->pages[page_index];

    /* Launcher pages share the same row as the home page and start at column 1. */
    lv_obj_t *tile = lv_tileview_add_tile(tileview, (uint8_t)(page_index + 1), 0, dir);
    ESP_RETURN_ON_FALSE(tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher tile failed");
    page->tile = tile;
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(fonts, tile);

#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
    if (system_ui_home_supports_scenes(width, height)) {
        lv_obj_t *decor = lv_image_create(tile);
        ESP_RETURN_ON_FALSE(decor != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher decor failed");
        lv_image_set_pivot(decor, 0, 0);
        lv_image_set_antialias(decor, false);
        lv_obj_remove_flag(decor, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(decor, LV_OBJ_FLAG_HIDDEN);
        page->decor_image = decor;
    }
#endif

    char header[48];
    snprintf(header, sizeof(header), "%u/%u",
             (unsigned)(page_index + 1), (unsigned)launcher->page_count);
    lv_obj_t *header_label = lv_label_create(tile);
    ESP_RETURN_ON_FALSE(header_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher header failed");
    lv_label_set_text(header_label, header);
    system_ui_apply_launcher_font(fonts, header_label);
    page->page_label = header_label;

    system_ui_launcher_grid_t grid = launcher_compute_grid((int32_t)width, (int32_t)height,
                                                           system_ui_fonts_launcher(fonts));
    size_t tiles_per_page = launcher_tiles_per_page(launcher);
    size_t start = page_index * tiles_per_page;
    system_ui_launcher_app_t *app = launcher_app_at(launcher, start);
    for (size_t i = 0; app && i < tiles_per_page; i++, app = app->next) {
        ESP_RETURN_ON_ERROR(launcher_create_app_card(launcher, tile, &grid, i, app, fonts, palette),
                            SYSTEM_UI_TAG, "create launcher app card failed");
    }
    return ESP_OK;
}

esp_err_t system_ui_launcher_create_pages_locked(system_ui_launcher_t *launcher,
                                                 lv_obj_t *tileview,
                                                 uint32_t width,
                                                 uint32_t height,
                                                 const system_ui_fonts_t *fonts,
                                                 const system_ui_home_theme_t *theme,
                                                 system_ui_launcher_tap_cb_t on_tap,
                                                 void *tap_ctx)
{
    if (!launcher || !tileview) {
        return ESP_ERR_INVALID_ARG;
    }
    launcher->on_tap = on_tap;
    launcher->tap_ctx = tap_ctx;
    free(launcher->pages);
    launcher->pages = NULL;
    if (launcher->page_count == 0) {
        return ESP_OK;
    }

    launcher->pages = calloc(launcher->page_count, sizeof(*launcher->pages));
    ESP_RETURN_ON_FALSE(launcher->pages != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "alloc launcher pages failed");

    system_ui_palette_t palette = system_ui_home_theme_palette(theme);
    for (size_t i = 0; i < launcher->page_count; i++) {
        ESP_RETURN_ON_ERROR(launcher_create_page_locked(launcher, tileview, i, width, height, fonts, &palette),
                            SYSTEM_UI_TAG, "create launcher page failed");
    }
    system_ui_launcher_apply_theme_locked(launcher, width, height, fonts, theme);
    return ESP_OK;
}

void system_ui_launcher_destroy_pages_locked(system_ui_launcher_t *launcher)
{
    if (!launcher) {
        return;
    }
    launcher_clear_header_dsc(launcher);
    free(launcher->pages);
    launcher->pages = NULL;
    launcher->page_count = 0;
    launcher->on_tap = NULL;
    launcher->tap_ctx = NULL;
    launcher_free_app_list(launcher);
}

size_t system_ui_launcher_app_count(const system_ui_launcher_t *launcher)
{
    return launcher ? launcher->app_count : 0;
}

lv_obj_t *system_ui_launcher_first_tile(const system_ui_launcher_t *launcher)
{
    if (!launcher || !launcher->pages || launcher->page_count == 0) {
        return NULL;
    }
    return launcher->pages[0].tile;
}
