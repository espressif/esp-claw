/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_ui_private.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "app_registry.h"
#include "esp_check.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"

#define SYSTEM_UI_LAUNCHER_MAX_ROWS 4
#define SYSTEM_UI_LAUNCHER_MAX_COLS 5
#define SYSTEM_UI_LAUNCHER_MIN_CELL_WIDTH 80
#define SYSTEM_UI_LAUNCHER_MAX_CELL_WIDTH 120
#define SYSTEM_UI_LAUNCHER_MAX_ICON_FILE_SIZE (32 * 1024)
#define SYSTEM_UI_LAUNCHER_MAX_ICON_DIM 128
#define SYSTEM_UI_LAUNCHER_TITLE_PAD_X 2
#define SYSTEM_UI_LAUNCHER_ICON_BG_COLOR 0x161B22
#define SYSTEM_UI_LAUNCHER_ICON_BORDER_COLOR 0x2A313C
#define SYSTEM_UI_LAUNCHER_ICON_PRESSED_OPA LV_OPA_50
#define SYSTEM_UI_LAUNCHER_ICON_RADIUS_DIV 5
#define SYSTEM_UI_LAUNCHER_ICON_MIN_RADIUS 10
#define SYSTEM_UI_LAUNCHER_ICON_MAX_RADIUS 20
#define SYSTEM_UI_LAUNCHER_TITLE_BG_OPA LV_OPA_60
#define SYSTEM_UI_LAUNCHER_TITLE_RADIUS 8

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

static system_ui_launcher_grid_t system_ui_launcher_compute_grid(int32_t width, int32_t height);

static size_t system_ui_launcher_tiles_per_page(void)
{
    return (size_t)s_ui.launcher_layout.rows * (size_t)s_ui.launcher_layout.cols;
}

static void system_ui_launcher_set_default_layout(void)
{
    system_ui_launcher_grid_t grid = system_ui_launcher_compute_grid(s_ui.width, s_ui.height);
    s_ui.launcher_layout.rows = grid.rows;
    s_ui.launcher_layout.cols = grid.cols;
}

static void system_ui_launcher_ensure_page_count(void)
{
    size_t tiles_per_page = system_ui_launcher_tiles_per_page();

    if (tiles_per_page > 0) {
        s_ui.launcher_page_count = (s_ui.launcher_app_count + tiles_per_page - 1) / tiles_per_page;
    }
}

static esp_err_t system_ui_launcher_read_binary_file(const char *path, uint8_t **out, size_t *out_size)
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
        return ESP_FAIL;
    }
    read_len = fread(buf, 1, (size_t)st.st_size, file);
    fclose(file);
    if (read_len != (size_t)st.st_size) {
        free(buf);
        return ESP_FAIL;
    }

    *out = buf;
    *out_size = read_len;
    return ESP_OK;
}

static bool system_ui_launcher_action_is_valid(const char *action)
{
    if (!action || action[0] != '/' || strstr(action, "..")) {
        return false;
    }
    return true;
}

static bool system_ui_launcher_icon_path_is_valid(const char *path)
{
    size_t len;

    if (!path || path[0] != '/' || strstr(path, "..")) {
        return false;
    }
    len = strlen(path);
    return (len > 4 && strcasecmp(path + len - 4, ".jpg") == 0) || (len > 5 && strcasecmp(path + len - 5, ".jpeg") == 0);
}

static void system_ui_launcher_unload_app_icon(system_ui_launcher_app_t *app)
{
    if (!app) {
        return;
    }
    free(app->icon_data);
    app->icon_data = NULL;
    app->icon_data_size = 0;
    app->icon_side = 0;
    memset(&app->icon_dsc, 0, sizeof(app->icon_dsc));
}

static void system_ui_launcher_unload_default_icon(void)
{
    free(s_ui.launcher_default_icon_data);
    s_ui.launcher_default_icon_data = NULL;
    s_ui.launcher_default_icon_data_size = 0;
    memset(&s_ui.launcher_default_icon_dsc, 0, sizeof(s_ui.launcher_default_icon_dsc));
}

static void system_ui_launcher_free_app_list(void)
{
    system_ui_launcher_app_t *app = s_ui.launcher_apps;

    while (app) {
        system_ui_launcher_app_t *next = app->next;
        system_ui_launcher_unload_app_icon(app);
        free(app);
        app = next;
    }
    s_ui.launcher_apps = NULL;
    s_ui.launcher_app_count = 0;
}

static void system_ui_launcher_unload_icons(void)
{
    system_ui_launcher_free_app_list();
    system_ui_launcher_unload_default_icon();
}

static void system_ui_launcher_scale_rgb565_box(const uint16_t *src_pixels,
                                                uint16_t src_w,
                                                uint16_t src_h,
                                                uint16_t *dst_pixels,
                                                uint16_t dst_w,
                                                uint16_t dst_h)
{
    for (uint16_t y = 0; y < dst_h; y++) {
        uint32_t y0 = ((uint32_t)y * src_h) / dst_h;
        uint32_t y1 = ((uint32_t)(y + 1) * src_h + dst_h - 1) / dst_h;
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        if (y1 > src_h) {
            y1 = src_h;
        }
        for (uint16_t x = 0; x < dst_w; x++) {
            uint32_t x0 = ((uint32_t)x * src_w) / dst_w;
            uint32_t x1 = ((uint32_t)(x + 1) * src_w + dst_w - 1) / dst_w;
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            if (x1 > src_w) {
                x1 = src_w;
            }
            uint32_t r_sum = 0;
            uint32_t g_sum = 0;
            uint32_t b_sum = 0;
            uint32_t count = (y1 - y0) * (x1 - x0);
            for (uint32_t sy = y0; sy < y1; sy++) {
                const uint16_t *row = src_pixels + (size_t)sy * src_w;
                for (uint32_t sx = x0; sx < x1; sx++) {
                    uint16_t px = row[sx];
                    r_sum += (px >> 11) & 0x1FU;
                    g_sum += (px >> 5) & 0x3FU;
                    b_sum += px & 0x1FU;
                }
            }
            uint32_t half = count / 2;
            uint32_t r = (r_sum + half) / count;
            uint32_t g = (g_sum + half) / count;
            uint32_t b = (b_sum + half) / count;
            dst_pixels[(size_t)y * dst_w + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

static void system_ui_launcher_scale_rgb565_bilinear(const uint16_t *src_pixels,
                                                     uint16_t src_w,
                                                     uint16_t src_h,
                                                     uint16_t *dst_pixels,
                                                     uint16_t dst_w,
                                                     uint16_t dst_h)
{
    for (uint16_t y = 0; y < dst_h; y++) {
        uint32_t gy = (dst_h > 1 && src_h > 1)
                      ? (uint32_t)(((uint64_t)y * (src_h - 1) * 256U) / (dst_h - 1))
                      : 0;
        uint32_t y0 = gy >> 8;
        uint32_t fy = gy & 0xFFU;
        uint32_t y1 = (y0 + 1 < src_h) ? (y0 + 1) : y0;
        for (uint16_t x = 0; x < dst_w; x++) {
            uint32_t gx = (dst_w > 1 && src_w > 1)
                          ? (uint32_t)(((uint64_t)x * (src_w - 1) * 256U) / (dst_w - 1))
                          : 0;
            uint32_t x0 = gx >> 8;
            uint32_t fx = gx & 0xFFU;
            uint32_t x1 = (x0 + 1 < src_w) ? (x0 + 1) : x0;

            uint16_t p00 = src_pixels[(size_t)y0 * src_w + x0];
            uint16_t p10 = src_pixels[(size_t)y0 * src_w + x1];
            uint16_t p01 = src_pixels[(size_t)y1 * src_w + x0];
            uint16_t p11 = src_pixels[(size_t)y1 * src_w + x1];

            uint32_t w00 = (256U - fx) * (256U - fy);
            uint32_t w10 = fx * (256U - fy);
            uint32_t w01 = (256U - fx) * fy;
            uint32_t w11 = fx * fy;

            uint32_t r = (((p00 >> 11) & 0x1FU) * w00 + ((p10 >> 11) & 0x1FU) * w10 +
                          ((p01 >> 11) & 0x1FU) * w01 + ((p11 >> 11) & 0x1FU) * w11 + 32768U) >> 16;
            uint32_t g = (((p00 >> 5) & 0x3FU) * w00 + ((p10 >> 5) & 0x3FU) * w10 +
                          ((p01 >> 5) & 0x3FU) * w01 + ((p11 >> 5) & 0x3FU) * w11 + 32768U) >> 16;
            uint32_t b = ((p00 & 0x1FU) * w00 + (p10 & 0x1FU) * w10 +
                          (p01 & 0x1FU) * w01 + (p11 & 0x1FU) * w11 + 32768U) >> 16;
            dst_pixels[(size_t)y * dst_w + x] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

static void system_ui_launcher_scale_rgb565(const uint8_t *src,
                                            uint16_t src_w,
                                            uint16_t src_h,
                                            uint8_t *dst,
                                            uint16_t dst_w,
                                            uint16_t dst_h)
{
    const uint16_t *src_pixels = (const uint16_t *)src;
    uint16_t *dst_pixels = (uint16_t *)dst;

    if (src_w == dst_w && src_h == dst_h) {
        memcpy(dst_pixels, src_pixels, (size_t)dst_w * dst_h * sizeof(uint16_t));
        return;
    }
    /* Box-average when downscaling to avoid aliasing; bilinear-interpolate when upscaling small icons. */
    if (src_w >= dst_w && src_h >= dst_h) {
        system_ui_launcher_scale_rgb565_box(src_pixels, src_w, src_h, dst_pixels, dst_w, dst_h);
    } else {
        system_ui_launcher_scale_rgb565_bilinear(src_pixels, src_w, src_h, dst_pixels, dst_w, dst_h);
    }
}

static esp_err_t system_ui_launcher_decode_jpeg_icon(const uint8_t *jpeg_data,
                                                     size_t jpeg_data_size,
                                                     uint16_t target_side,
                                                     uint8_t **out_pixels,
                                                     size_t *out_pixels_size)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_io_t io = {0};
    jpeg_dec_header_info_t header = {0};
    uint8_t *decoded = NULL;
    uint8_t *scaled = NULL;
    int decoded_len = 0;
    jpeg_error_t jpeg_err;

    ESP_RETURN_ON_FALSE(jpeg_data && jpeg_data_size > 0 && jpeg_data_size <= INT_MAX && target_side > 0 && out_pixels && out_pixels_size,
                        ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid jpeg icon args");
    *out_pixels = NULL;
    *out_pixels_size = 0;

    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_err = jpeg_dec_open(&config, &decoder);
    ESP_RETURN_ON_FALSE(jpeg_err == JPEG_ERR_OK, ESP_FAIL, SYSTEM_UI_TAG, "jpeg icon decoder open failed: %d", jpeg_err);

    io.inbuf = (uint8_t *)jpeg_data;
    io.inbuf_len = (int)jpeg_data_size;
    jpeg_err = jpeg_dec_parse_header(decoder, &io, &header);
    if (jpeg_err != JPEG_ERR_OK || header.width == 0 || header.height == 0) {
        ESP_LOGW(SYSTEM_UI_TAG, "jpeg icon header invalid: err=%d size=%ux%u", jpeg_err, (unsigned)header.width, (unsigned)header.height);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_ARG;
    }
    /* Enforce the 128x128 icon dimension cap so temporary RGB565 decode memory stays bounded. */
    if (header.width > SYSTEM_UI_LAUNCHER_MAX_ICON_DIM || header.height > SYSTEM_UI_LAUNCHER_MAX_ICON_DIM) {
        ESP_LOGW(SYSTEM_UI_TAG, "jpeg icon exceeds %ux%u: %ux%u", (unsigned)SYSTEM_UI_LAUNCHER_MAX_ICON_DIM, (unsigned)SYSTEM_UI_LAUNCHER_MAX_ICON_DIM, (unsigned)header.width, (unsigned)header.height);
        jpeg_dec_close(decoder);
        return ESP_ERR_INVALID_SIZE;
    }

    decoded_len = (int)header.width * (int)header.height * (int)sizeof(uint16_t);
    decoded = (uint8_t *)jpeg_calloc_align((size_t)decoded_len, 16);
    if (!decoded) {
        ESP_LOGE(SYSTEM_UI_TAG, "alloc decoded jpeg icon failed: %d bytes", decoded_len);
        jpeg_dec_close(decoder);
        return ESP_ERR_NO_MEM;
    }

    io.outbuf = decoded;
    jpeg_err = jpeg_dec_process(decoder, &io);
    jpeg_dec_close(decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGW(SYSTEM_UI_TAG, "jpeg icon decode failed: %d", jpeg_err);
        jpeg_free_align(decoded);
        return ESP_FAIL;
    }

    scaled = calloc(1, (size_t)target_side * target_side * sizeof(uint16_t));
    if (!scaled) {
        ESP_LOGE(SYSTEM_UI_TAG, "alloc scaled launcher icon failed");
        jpeg_free_align(decoded);
        return ESP_ERR_NO_MEM;
    }
    system_ui_launcher_scale_rgb565(decoded, header.width, header.height, scaled, target_side, target_side);
    jpeg_free_align(decoded);

    *out_pixels = scaled;
    *out_pixels_size = (size_t)target_side * target_side * sizeof(uint16_t);
    return ESP_OK;
}

static esp_err_t system_ui_launcher_load_icon_file(const char *path,
                                                   uint16_t target_side,
                                                   lv_image_dsc_t *out_dsc,
                                                   uint8_t **out_data,
                                                   size_t *out_data_size)
{
    uint8_t *file_data = NULL;
    size_t file_data_size = 0;
    uint8_t *pixels = NULL;
    size_t pixels_size = 0;
    esp_err_t ret;

    ESP_RETURN_ON_FALSE(path && target_side > 0 && out_dsc && out_data && out_data_size,
                        ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid icon file args");
    ret = system_ui_launcher_read_binary_file(path, &file_data, &file_data_size);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = system_ui_launcher_decode_jpeg_icon(file_data, file_data_size, target_side, &pixels, &pixels_size);
    free(file_data);
    if (ret != ESP_OK) {
        return ret;
    }

    memset(out_dsc, 0, sizeof(*out_dsc));
    out_dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    out_dsc->header.cf = LV_COLOR_FORMAT_RGB565;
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

static esp_err_t system_ui_launcher_load_app_icon(system_ui_launcher_app_t *app, int32_t target_side)
{
    lv_image_dsc_t icon = {0};
    uint8_t *data = NULL;
    size_t data_size = 0;
    esp_err_t ret;

    ESP_RETURN_ON_FALSE(app && target_side > 0 && target_side <= UINT16_MAX, ESP_ERR_INVALID_ARG, SYSTEM_UI_TAG, "invalid launcher app icon args");
    if (!app->icon_path[0]) {
        return ESP_ERR_NOT_FOUND;
    }
    if (app->icon_data && app->icon_side == (uint16_t)target_side) {
        return ESP_OK;
    }
    ret = system_ui_launcher_load_icon_file(app->icon_path, (uint16_t)target_side, &icon, &data, &data_size);
    if (ret != ESP_OK) {
        return ret;
    }
    system_ui_launcher_unload_app_icon(app);
    app->icon_dsc = icon;
    app->icon_data = data;
    app->icon_data_size = data_size;
    app->icon_side = (uint16_t)target_side;
    return ESP_OK;
}

static int system_ui_launcher_compare_app(const system_ui_launcher_app_t *a, const system_ui_launcher_app_t *b)
{
    if (a->order != b->order) {
        return a->order < b->order ? -1 : 1;
    }
    return strcmp(a->title, b->title);
}

static void system_ui_launcher_insert_app_sorted(system_ui_launcher_app_t *app)
{
    system_ui_launcher_app_t **cursor = &s_ui.launcher_apps;

    while (*cursor && system_ui_launcher_compare_app(*cursor, app) <= 0) {
        cursor = &(*cursor)->next;
    }
    app->next = *cursor;
    *cursor = app;
    s_ui.launcher_app_count++;
}

static esp_err_t system_ui_launcher_add_entry(const app_registry_entry_t *entry, void *user_ctx)
{
    system_ui_launcher_app_t *app = NULL;
    const char *title;

    (void)user_ctx;

    if (!entry || !entry->visible) {
        return ESP_OK;
    }
    title = entry->display_name ? entry->display_name : entry->app_id;
    if (!entry->app_id || !entry->app_id[0] || !title || !title[0] || !entry->entry || !system_ui_launcher_action_is_valid(entry->entry)) {
        ESP_LOGW(SYSTEM_UI_TAG, "skip invalid launcher entry: id=%s", entry && entry->app_id ? entry->app_id : "(null)");
        return ESP_OK;
    }
    if (entry->icon && !system_ui_launcher_icon_path_is_valid(entry->icon)) {
        ESP_LOGW(SYSTEM_UI_TAG, "ignore invalid launcher icon: id=%s", entry->app_id);
    }

    app = calloc(1, sizeof(*app));
    ESP_RETURN_ON_FALSE(app != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "alloc launcher app failed");

    if (strlcpy(app->id, entry->app_id, sizeof(app->id)) >= sizeof(app->id) ||
            strlcpy(app->title, title, sizeof(app->title)) >= sizeof(app->title) ||
            strlcpy(app->action, entry->entry, sizeof(app->action)) >= sizeof(app->action)) {
        ESP_LOGW(SYSTEM_UI_TAG, "skip launcher app with long fields: id=%s", entry->app_id);
        free(app);
        return ESP_OK;
    }
    app->order = entry->order;
    if (entry->args_json && strlcpy(app->args_json, entry->args_json, sizeof(app->args_json)) >= sizeof(app->args_json)) {
        ESP_LOGW(SYSTEM_UI_TAG, "skip launcher app with long args: id=%s", entry->app_id);
        free(app);
        return ESP_OK;
    }
    if (entry->icon && system_ui_launcher_icon_path_is_valid(entry->icon)) {
        if (strlcpy(app->icon_path, entry->icon, sizeof(app->icon_path)) >= sizeof(app->icon_path)) {
            ESP_LOGW(SYSTEM_UI_TAG, "ignore long launcher icon path: id=%s", entry->app_id);
            app->icon_path[0] = '\0';
        }
    }

    system_ui_launcher_insert_app_sorted(app);
    return ESP_OK;
}

esp_err_t system_ui_launcher_load_locked(void)
{
    esp_err_t ret;

    system_ui_launcher_unload_icons();
    s_ui.launcher_page_count = 0;
    system_ui_launcher_set_default_layout();

    // The registry owns the capacity limit; paginate all visible entries.
    ret = app_registry_foreach(system_ui_launcher_add_entry, NULL);
    if (ret == ESP_ERR_INVALID_STATE) {
        ESP_LOGI(SYSTEM_UI_TAG, "launcher registry not ready");
        system_ui_launcher_ensure_page_count();
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(ret, SYSTEM_UI_TAG, "load launcher entries failed");

    system_ui_launcher_ensure_page_count();
    ESP_LOGI(SYSTEM_UI_TAG, "loaded %u launcher apps in %u pages",
             (unsigned)s_ui.launcher_app_count, (unsigned)s_ui.launcher_page_count);
    return ESP_OK;
}

static int32_t launcher_scene_header_y(int32_t height)
{
    return system_ui_clamp_i32(height / 20, 8, 40);
}

static system_ui_launcher_grid_t system_ui_launcher_compute_grid(int32_t width, int32_t height)
{
    int32_t short_side = system_ui_min_i32(width, height);
    int32_t margin = system_ui_clamp_i32(short_side / 15, 14, 30);
    int32_t gap = system_ui_clamp_i32(short_side / 22, 10, 20);
    int32_t header_h = system_ui_clamp_i32(short_side / 9, 28, 44);
    const lv_font_t *label_font = s_ui.launcher_font ? s_ui.launcher_font : (s_ui.font ? s_ui.font : lv_font_get_default());
    int32_t line_h = lv_font_get_line_height(label_font);
    int32_t title_h = system_ui_clamp_i32(line_h + 4, 20, 32);
    int32_t icon_title_gap = system_ui_clamp_i32(short_side / 44, 5, 8);
    int32_t grid_top = system_ui_max_i32(header_h + margin / 3, launcher_scene_header_y(height) + line_h);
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

static void system_ui_launcher_app_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_CLICKED) {
        return;
    }
    system_ui_launcher_app_t *app = (system_ui_launcher_app_t *)lv_event_get_user_data(event);
    if (!app) {
        return;
    }

    if (system_ui_callback_lock() != ESP_OK) {
        return;
    }
    system_ui_launcher_request_t *request = &s_ui.launcher_request;
    strlcpy(request->id, app->id, sizeof(request->id));
    strlcpy(request->title, app->title, sizeof(request->title));
    strlcpy(request->action, app->action, sizeof(request->action));
    strlcpy(request->args_json, app->args_json, sizeof(request->args_json));
    s_ui.launcher_request_pending = true;
    system_ui_callback_unlock();

    system_ui_work_event_t work_event = {
        .type = SYSTEM_UI_WORK_EVENT_LAUNCHER_SELECT,
        .generation = s_ui.generation,
    };
    (void)system_ui_post_work_event(&work_event, 0);
}

static esp_err_t system_ui_launcher_create_app_card(lv_obj_t *tile,
                                                    const system_ui_launcher_grid_t *grid,
                                                    size_t tile_index,
                                                    system_ui_launcher_app_t *app)
{
    int32_t col = (int32_t)(tile_index % (size_t)grid->cols);
    int32_t row = (int32_t)(tile_index / (size_t)grid->cols);
    int32_t cell_x = grid->x + col * (grid->cell_w + grid->gap);
    int32_t cell_y = grid->y + row * (grid->tile_h + grid->gap);
    const lv_image_dsc_t *icon = NULL;

    lv_obj_t *card = lv_obj_create(tile);
    ESP_RETURN_ON_FALSE(card != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher card failed");
    lv_obj_set_pos(card, cell_x, cell_y);
    lv_obj_set_size(card, grid->cell_w, grid->tile_h);
    lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(card, system_ui_color(SYSTEM_UI_COLOR_TEXT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(card, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    ESP_RETURN_ON_FALSE(lv_obj_add_event_cb(card, system_ui_launcher_app_event_cb, LV_EVENT_CLICKED, app) != NULL,
                        ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "register launcher card click failed");
    system_ui_add_click_feedback(card);

    /* Decode lazily with the exact side selected by the current parent grid. */
    if (app->icon_path[0]) {
        esp_err_t ret = system_ui_launcher_load_app_icon(app, grid->icon);
        if (ret != ESP_OK) {
            ESP_LOGW(SYSTEM_UI_TAG, "launcher icon load failed: title=%s size=%ld err=%s", app->title, (long)grid->icon, esp_err_to_name(ret));
        }
    }
    if (app->icon_data) {
        icon = &app->icon_dsc;
    } else if (s_ui.launcher_default_icon_data) {
        icon = &s_ui.launcher_default_icon_dsc;
    }

    int32_t icon_radius = system_ui_clamp_i32(grid->icon / SYSTEM_UI_LAUNCHER_ICON_RADIUS_DIV,
                                              SYSTEM_UI_LAUNCHER_ICON_MIN_RADIUS,
                                              SYSTEM_UI_LAUNCHER_ICON_MAX_RADIUS);
    lv_obj_t *icon_box = lv_obj_create(card);
    ESP_RETURN_ON_FALSE(icon_box != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher icon box failed");
    lv_obj_set_size(icon_box, grid->icon, grid->icon);
    lv_obj_align(icon_box, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(icon_box, icon_radius, 0);
    lv_obj_set_style_clip_corner(icon_box, true, 0);
    lv_obj_set_style_bg_color(icon_box, system_ui_color(SYSTEM_UI_LAUNCHER_ICON_BG_COLOR), 0);
    lv_obj_set_style_bg_opa(icon_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(icon_box, system_ui_color(SYSTEM_UI_LAUNCHER_ICON_BORDER_COLOR), 0);
    lv_obj_set_style_border_width(icon_box, 1, 0);
    lv_obj_set_style_border_post(icon_box, true, 0);
    lv_obj_set_style_pad_all(icon_box, 0, 0);
    lv_obj_clear_flag(icon_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    if (icon) {
        lv_obj_t *image = lv_image_create(icon_box);
        ESP_RETURN_ON_FALSE(image != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher image failed");
        lv_image_set_src(image, icon);
        if (icon->header.w > 0 && icon->header.h > 0) {
            uint32_t max_dim = icon->header.w > icon->header.h ? icon->header.w : icon->header.h;
            if ((int32_t)max_dim != grid->icon) {
                lv_image_set_scale(image, (uint32_t)(grid->icon * LV_SCALE_NONE / max_dim));
            }
        }
        lv_obj_center(image);
        lv_obj_remove_flag(image, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_t *icon_label = lv_label_create(icon_box);
        ESP_RETURN_ON_FALSE(icon_label != NULL, ESP_ERR_NO_MEM,
                            SYSTEM_UI_TAG, "create launcher icon label failed");
        lv_label_set_text(icon_label, "APP");
        lv_obj_set_style_text_color(icon_label, system_ui_color(SYSTEM_UI_COLOR_MUTED), 0);
        lv_obj_set_style_text_align(icon_label, LV_TEXT_ALIGN_CENTER, 0);
        system_ui_apply_launcher_font(icon_label);
        lv_obj_remove_flag(icon_label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_center(icon_label);
    }

    lv_obj_t *label = lv_label_create(card);
    ESP_RETURN_ON_FALSE(label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher label failed");
    lv_label_set_text(label, app->title);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_size(label,
                    grid->cell_w - SYSTEM_UI_LAUNCHER_TITLE_PAD_X * 2,
                    grid->title_h);
    app->title_label = label;
    lv_obj_set_style_bg_color(label, lv_color_black(), 0);
    lv_obj_set_style_radius(label, SYSTEM_UI_LAUNCHER_TITLE_RADIUS, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    system_ui_apply_launcher_font(label);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, grid->icon + grid->icon_title_gap);
    return ESP_OK;
}

static system_ui_launcher_app_t *system_ui_launcher_app_at(size_t index)
{
    system_ui_launcher_app_t *app = s_ui.launcher_apps;

    while (app && index > 0) {
        app = app->next;
        index--;
    }
    return app;
}

void system_ui_launcher_apply_theme_locked(void)
{
    bool scene = s_ui.home_theme.background != NULL;
    lv_color_t text = system_ui_color(scene ? s_ui.home_theme.text : SYSTEM_UI_COLOR_TEXT);
    lv_color_t muted = system_ui_color(scene ? s_ui.home_theme.muted : SYSTEM_UI_COLOR_MUTED);
    int32_t short_side = system_ui_short_side_from(s_ui.width, s_ui.height);
    int32_t header_pad = scene ? short_side / 8 : system_ui_clamp_i32(short_side / 16, 14, 30);
    int32_t header_y = scene ? launcher_scene_header_y(s_ui.height) : system_ui_clamp_i32(short_side / 28, 8, 16);

    // Repaint existing pages in place, preserving the active page and decoded icons.
    for (uint32_t i = 0; i < lv_obj_get_child_count(s_ui.tileview); ++i) {
        lv_obj_t *tile = lv_obj_get_child(s_ui.tileview, i);
        if (tile == s_ui.home_tile) {
            continue;
        }
        lv_obj_t *header = lv_obj_get_child_by_type(tile, 0, &lv_label_class);
        if (header) {
            lv_obj_set_style_text_color(header, muted, 0);
            lv_obj_align(header, LV_ALIGN_TOP_RIGHT, -header_pad, header_y);
        }
        lv_obj_invalidate(tile);
    }
    for (system_ui_launcher_app_t *app = s_ui.launcher_apps; app; app = app->next) {
        if (app->title_label) {
            lv_obj_set_style_text_color(app->title_label, text, 0);
            lv_obj_set_style_bg_opa(app->title_label, scene ? SYSTEM_UI_LAUNCHER_TITLE_BG_OPA : LV_OPA_TRANSP, 0);
        }
    }
}

static esp_err_t system_ui_launcher_create_page_locked(size_t page_index)
{
    lv_dir_t dir = LV_DIR_LEFT;
    if (page_index + 1 < s_ui.launcher_page_count) {
        dir |= LV_DIR_RIGHT;
    }

    /* Launcher pages share the same row as the clock page and start at column 1. */
    lv_obj_t *tile = lv_tileview_add_tile(s_ui.tileview, (uint8_t)(page_index + 1), 0, dir);
    ESP_RETURN_ON_FALSE(tile != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher tile failed");
    if (page_index == 0) {
        s_ui.launcher_first_tile = tile;
    }
    lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    system_ui_apply_font(tile);

    char header[48];
    snprintf(header, sizeof(header), "%u/%u",
             (unsigned)(page_index + 1), (unsigned)s_ui.launcher_page_count);
    lv_obj_t *header_label = lv_label_create(tile);
    ESP_RETURN_ON_FALSE(header_label != NULL, ESP_ERR_NO_MEM, SYSTEM_UI_TAG, "create launcher header failed");
    lv_label_set_text(header_label, header);
    system_ui_apply_launcher_font(header_label);

    system_ui_launcher_grid_t grid =
        system_ui_launcher_compute_grid((int32_t)s_ui.width, (int32_t)s_ui.height);
    size_t tiles_per_page = system_ui_launcher_tiles_per_page();
    size_t start = page_index * tiles_per_page;
    system_ui_launcher_app_t *app = system_ui_launcher_app_at(start);
    for (size_t i = 0; app && i < tiles_per_page; i++, app = app->next) {
        ESP_RETURN_ON_ERROR(system_ui_launcher_create_app_card(tile, &grid, i, app), SYSTEM_UI_TAG, "create launcher app card failed");
    }
    return ESP_OK;
}

esp_err_t system_ui_launcher_create_pages_locked(void)
{
    for (size_t i = 0; i < s_ui.launcher_page_count; i++) {
        ESP_RETURN_ON_ERROR(system_ui_launcher_create_page_locked(i),
                            SYSTEM_UI_TAG, "create launcher page failed");
    }
    system_ui_launcher_apply_theme_locked();
    return ESP_OK;
}

void system_ui_launcher_delete_locked(void)
{
    system_ui_launcher_unload_icons();
    s_ui.launcher_page_count = 0;
    s_ui.launcher_first_tile = NULL;
}

esp_err_t system_ui_launcher_set_select_callback(system_ui_launcher_select_cb_t cb, void *user_ctx)
{
    ESP_RETURN_ON_FALSE(s_ui.started, ESP_ERR_INVALID_STATE, SYSTEM_UI_TAG, "runtime not started");
    ESP_RETURN_ON_ERROR(system_ui_callback_lock(), SYSTEM_UI_TAG, "callback lock failed");
    s_ui.launcher_select_cb = cb;
    s_ui.launcher_select_user_ctx = user_ctx;
    system_ui_callback_unlock();
    return ESP_OK;
}
