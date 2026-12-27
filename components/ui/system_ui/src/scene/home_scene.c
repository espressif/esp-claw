/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "home_theme.h"
#include "system_ui_private.h"

#include <stdlib.h>
#include <string.h>

#include <dirent.h>
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <sys/stat.h>

#include "claw_json.h"
#include "claw_paths.h"
#include "esp_heap_caps.h"
#include "lobster/lobster_raster.h"
#include "png.h"

#define THEME_MANIFEST_MAX 4096
#define THEME_PNG_MAX (256 * 1024)
#define THEME_PATH_CAPACITY 160
#define THEME_VERSION 1
#define THEME_RGB_CHANNELS 3U
#define THEME_RGBA_CHANNELS 4U
#define THEME_BACKGROUND_MAX_BYTES (1280U * 1024U)
#define THEME_LAUNCHER_HEADER_MAX_BYTES (256U * 1024U)
#define THEME_MANIFEST "theme.json"

static const char *string_field(const cJSON *object, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
}

static bool read_color(const cJSON *palette, const char *key, uint32_t *out)
{
    const char *color = string_field(palette, key);
    if (!color || color[0] != '#' || strlen(color) != 7 || strspn(color + 1, "0123456789abcdefABCDEF") != 6) {
        return false;
    }
    *out = strtoul(color + 1, NULL, 16);
    return true;
}

static bool valid_png_name(const char *name)
{
    size_t length = name ? strlen(name) : 0;
    return length > 4 && !strcmp(name + length - 4, ".png") && system_ui_theme_stem_valid(name, length - 4);
}

static esp_err_t package_file(claw_path_root_t root, const char *id, const char *name, char *path, size_t limit)
{
    char relative[THEME_PATH_CAPACITY];
    int n = snprintf(relative, sizeof(relative), "themes/%s/%s", id, name);
    if (n < 0 || n >= sizeof(relative)) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = claw_paths_join(root, relative, path, THEME_PATH_CAPACITY);
    if (err != ESP_OK) {
        return err == ESP_ERR_INVALID_STATE ? ESP_ERR_NOT_FOUND : err;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    return S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= limit ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t read_manifest(const char *path, cJSON **out)
{
    char *buffer = malloc(THEME_MANIFEST_MAX + 1);
    if (!buffer) {
        return ESP_ERR_NO_MEM;
    }
    FILE *file = fopen(path, "rb");
    esp_err_t err = ESP_FAIL;
    if (file) {
        size_t bytes = fread(buffer, 1, THEME_MANIFEST_MAX + 1, file);
        if (!ferror(file)) {
            *out = claw_json_parse_bounded(buffer, bytes, THEME_MANIFEST_MAX);
            err = *out ? ESP_OK : ESP_ERR_INVALID_ARG;
        }
        fclose(file);
    }
    free(buffer);
    buffer = NULL;
    return err;
}

static esp_err_t allocate_background(system_ui_home_theme_t *theme, uint32_t width, uint32_t height)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (width > UINT16_MAX / sizeof(uint16_t) || height > UINT16_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (height <= THEME_BACKGROUND_MAX_BYTES / sizeof(uint16_t) / width) {
        theme->background = heap_caps_malloc(width * height * sizeof(uint16_t), caps);
    }
    if (!theme->background) {
        // Retain only the original square when a display-size allocation is too costly.
        width = height = LOBSTER_BACKGROUND_SIDE;
        theme->background = heap_caps_malloc(width * height * sizeof(uint16_t), caps);
    }
    theme->background_width = width;
    theme->background_height = height;
    return theme->background ? ESP_OK : ESP_ERR_NO_MEM;
}

static void store_background_row(system_ui_home_theme_t *theme, unsigned y, const uint8_t *row)
{
    // Scale the square to the longer edge, writing only the visible center crop.
    const int width = theme->background_width;
    const int height = theme->background_height;
    const int side = width > height ? width : height;
    const int left = (side - width) / 2;
    const int top = (side - height) / 2;
    const int first = (y * side + LOBSTER_BACKGROUND_SIDE - 1) / LOBSTER_BACKGROUND_SIDE;
    const int end = ((y + 1) * side + LOBSTER_BACKGROUND_SIDE - 1) / LOBSTER_BACKGROUND_SIDE;
    if (first == end || end <= top || first >= top + height) {
        return;
    }
    int start = first < top ? top : first;
    uint16_t *dst = theme->background + (start - top) * width;
    for (int x = 0; x < width; ++x) {
        int column = (x + left) * LOBSTER_BACKGROUND_SIDE / side;
        const uint8_t *rgb = row + column * THEME_RGB_CHANNELS;
        dst[x] = lobster_rgb(rgb[0], rgb[1], rgb[2]);
    }
    for (int i = start + 1; i < end && i < top + height; ++i) {
        memcpy(dst + (i - start) * width, dst, width * sizeof(*dst));
    }
}

typedef enum {
    THEME_ASSET_BACKGROUND = 0,
    THEME_ASSET_HEAD_ATTACHMENT,
    THEME_ASSET_LAUNCHER_HEADER,
} theme_asset_kind_t;

typedef struct {
    unsigned width;
    unsigned height;
    int color_type;
    size_t row_bytes;
} theme_asset_spec_t;

static const theme_asset_spec_t s_asset_specs[] = {
    [THEME_ASSET_BACKGROUND] = {
        LOBSTER_BACKGROUND_SIDE, LOBSTER_BACKGROUND_SIDE, PNG_COLOR_TYPE_RGB,
        LOBSTER_BACKGROUND_SIDE * THEME_RGB_CHANNELS,
    },
    [THEME_ASSET_HEAD_ATTACHMENT] = {
        LOBSTER_ATTACHMENT_WIDTH, LOBSTER_ATTACHMENT_HEIGHT, PNG_COLOR_TYPE_RGBA, 0,
    },
    [THEME_ASSET_LAUNCHER_HEADER] = {
        SYSTEM_UI_LAUNCHER_HEADER_WIDTH, SYSTEM_UI_LAUNCHER_HEADER_HEIGHT, PNG_COLOR_TYPE_RGBA,
        SYSTEM_UI_LAUNCHER_HEADER_WIDTH * THEME_RGBA_CHANNELS,
    },
};

typedef struct {
    uint32_t panel_w;
    uint32_t panel_h;
    bool header_scaled;
} theme_decode_ctx_t;

static esp_err_t allocate_launcher_header(system_ui_home_theme_t *theme, uint32_t width, uint32_t height,
                                          bool *out_scaled)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    uint32_t side = width > height ? width : height;
    uint32_t scaled_h = (SYSTEM_UI_LAUNCHER_HEADER_HEIGHT * side + SYSTEM_UI_LAUNCHER_HEADER_WIDTH - 1U) /
                        SYSTEM_UI_LAUNCHER_HEADER_WIDTH;
    *out_scaled = false;
    if (width > 0 && width <= UINT16_MAX / sizeof(uint16_t) && scaled_h > 0 && scaled_h <= UINT16_MAX &&
            (uint64_t)width * scaled_h * (sizeof(uint16_t) + sizeof(uint8_t)) <= THEME_LAUNCHER_HEADER_MAX_BYTES) {
        size_t bytes = (size_t)width * (size_t)scaled_h * (sizeof(uint16_t) + sizeof(uint8_t));
        theme->launcher_header = heap_caps_malloc(bytes, caps);
        if (theme->launcher_header) {
            theme->launcher_header_width = (uint16_t)width;
            theme->launcher_header_height = (uint16_t)scaled_h;
            *out_scaled = true;
            return ESP_OK;
        }
    }
    // Retain the native header strip when a display-width cache exceeds the budget or fails allocation.
    theme->launcher_header = heap_caps_malloc(SYSTEM_UI_LAUNCHER_HEADER_BYTES, caps);
    theme->launcher_header_width = SYSTEM_UI_LAUNCHER_HEADER_WIDTH;
    theme->launcher_header_height = SYSTEM_UI_LAUNCHER_HEADER_HEIGHT;
    return theme->launcher_header ? ESP_OK : ESP_ERR_NO_MEM;
}

static void store_launcher_header_row(system_ui_home_theme_t *theme, unsigned y, const uint8_t *row,
                                      const theme_decode_ctx_t *ctx)
{
    const uint32_t dst_w = theme->launcher_header_width;
    const uint32_t dst_h = theme->launcher_header_height;
    uint16_t *rgb_base = (uint16_t *)theme->launcher_header;
    uint8_t *alpha_base = theme->launcher_header + (size_t)dst_w * (size_t)dst_h * sizeof(uint16_t);

    if (!ctx || !ctx->header_scaled) {
        for (uint32_t x = 0; x < dst_w; ++x) {
            const uint8_t *px = row + x * THEME_RGBA_CHANNELS;
            size_t idx = (size_t)y * dst_w + x;
            rgb_base[idx] = lobster_rgb(px[0], px[1], px[2]);
            alpha_base[idx] = px[3];
        }
        return;
    }

    // Match store_background_row() cover scaling so the header aligns with the wallpaper horizontally.
    const uint32_t side = ctx->panel_w > ctx->panel_h ? ctx->panel_w : ctx->panel_h;
    const uint32_t left = (side - dst_w) / 2U;
    const uint32_t first = (y * side + SYSTEM_UI_LAUNCHER_HEADER_WIDTH - 1U) / SYSTEM_UI_LAUNCHER_HEADER_WIDTH;
    const uint32_t end = ((y + 1U) * side + SYSTEM_UI_LAUNCHER_HEADER_WIDTH - 1U) / SYSTEM_UI_LAUNCHER_HEADER_WIDTH;
    if (first == end || first >= dst_h) {
        return;
    }
    uint16_t *dst_rgb = rgb_base + (size_t)first * dst_w;
    uint8_t *dst_alpha = alpha_base + (size_t)first * dst_w;
    for (uint32_t x = 0; x < dst_w; ++x) {
        uint32_t column = (x + left) * SYSTEM_UI_LAUNCHER_HEADER_WIDTH / side;
        const uint8_t *px = row + column * THEME_RGBA_CHANNELS;
        dst_rgb[x] = lobster_rgb(px[0], px[1], px[2]);
        dst_alpha[x] = px[3];
    }
    for (uint32_t i = first + 1U; i < end && i < dst_h; ++i) {
        memcpy(dst_rgb + (size_t)(i - first) * dst_w, dst_rgb, (size_t)dst_w * sizeof(*dst_rgb));
        memcpy(dst_alpha + (size_t)(i - first) * dst_w, dst_alpha, (size_t)dst_w * sizeof(*dst_alpha));
    }
}

// Keep allocations in the caller so libpng's longjmp cannot bypass cleanup.
static esp_err_t decode_png(FILE *file, png_structp png, png_infop info, uint8_t *row, theme_asset_kind_t kind,
                            system_ui_home_theme_t *theme, const theme_decode_ctx_t *ctx)
{
    if (setjmp(png_jmpbuf(png))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const theme_asset_spec_t *spec = &s_asset_specs[kind];
    png_init_io(png, file);
    png_set_user_limits(png, spec->width, spec->height);
    png_set_crc_action(png, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
    png_set_keep_unknown_chunks(png, PNG_HANDLE_CHUNK_NEVER, NULL, -1);
    png_read_info(png, info);
    if (png_get_image_width(png, info) != spec->width || png_get_image_height(png, info) != spec->height ||
            png_get_bit_depth(png, info) != 8 || png_get_interlace_type(png, info) != PNG_INTERLACE_NONE ||
            png_get_color_type(png, info) != spec->color_type) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned y = 0; y < spec->height; ++y) {
        if (kind == THEME_ASSET_HEAD_ATTACHMENT) {
            png_read_row(png, theme->head_attachment + y * spec->width * LOBSTER_ATTACHMENT_CHANNELS, NULL);
        } else if (kind == THEME_ASSET_LAUNCHER_HEADER) {
            png_read_row(png, row, NULL);
            store_launcher_header_row(theme, y, row, ctx);
        } else {
            png_read_row(png, row, NULL);
            store_background_row(theme, y, row);
        }
    }
    png_read_end(png, NULL);
    return ESP_OK;
}

static esp_err_t load_png(const char *path, theme_asset_kind_t kind, system_ui_home_theme_t *theme,
                          const theme_decode_ctx_t *ctx)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        return ESP_FAIL;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    size_t row_bytes = s_asset_specs[kind].row_bytes;
    uint8_t *row = row_bytes ? malloc(row_bytes) : NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (info && (!row_bytes || row)) {
        err = decode_png(file, png, info, row, kind, theme, ctx);
    }
    free(row);
    row = NULL;
    png_destroy_read_struct(&png, &info, NULL);
    fclose(file);
    return err;
}

static esp_err_t load_optional_asset(claw_path_root_t root, const char *id, const char *name,
                                     theme_asset_kind_t kind, size_t bytes, uint8_t **dst,
                                     system_ui_home_theme_t *theme, char *path)
{
    if (!name) {
        return ESP_OK;
    }
    esp_err_t err = package_file(root, id, name, path, THEME_PNG_MAX);
    if (err != ESP_OK) {
        return err;
    }
    *dst = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return *dst ? load_png(path, kind, theme, NULL) : ESP_ERR_NO_MEM;
}

static bool read_optional_color(const cJSON *palette, const char *key, uint32_t *out)
{
    if (!cJSON_GetObjectItemCaseSensitive(palette, key)) {
        return true;
    }
    return read_color(palette, key, out);
}

static esp_err_t load_scene(claw_path_root_t root, const char *id, const cJSON *manifest, uint32_t width, uint32_t height,
                            system_ui_home_theme_t *theme, bool metadata_only)
{
    theme->kind = SYSTEM_UI_HOME_THEME_SCENE;
    theme->palette = (system_ui_palette_t) {
        .backdrop = SYSTEM_UI_COLOR_CLASSIC_BG,
        .text = SYSTEM_UI_COLOR_TEXT,
        .muted = SYSTEM_UI_COLOR_MUTED,
        .surface = SYSTEM_UI_COLOR_SURFACE,
        .border = SYSTEM_UI_COLOR_BORDER,
    };
    const cJSON *palette = cJSON_GetObjectItemCaseSensitive(manifest, "palette");
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(manifest, "assets");
    const char *package_id = string_field(manifest, "id");
    const char *name = string_field(manifest, "name");
    const char *layout = string_field(manifest, "template");
    const char *background = string_field(assets, "background");
    const char *head = string_field(assets, "head_attachment");
    const char *launcher_header = string_field(assets, "launcher_header");
    const cJSON *show_antennae = cJSON_GetObjectItemCaseSensitive(manifest, "show_antennae");
    if (cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(manifest, "version")) != THEME_VERSION ||
            !package_id || strcmp(package_id, id) || !name || !*name || !layout || strcmp(layout, "scene") ||
            !read_color(palette, "text", &theme->palette.text) ||
            !read_color(palette, "muted", &theme->palette.muted) ||
            !read_optional_color(palette, "background", &theme->palette.backdrop) ||
            !read_optional_color(palette, "surface", &theme->palette.surface) ||
            !read_optional_color(palette, "border", &theme->palette.border) ||
            !valid_png_name(background) ||
            (cJSON_GetObjectItemCaseSensitive(assets, "head_attachment") && !valid_png_name(head)) ||
            (cJSON_GetObjectItemCaseSensitive(assets, "launcher_header") && !valid_png_name(launcher_header)) ||
            (show_antennae && !cJSON_IsBool(show_antennae))) {
        return ESP_ERR_INVALID_ARG;
    }
    // Hide antennae by default when a head attachment is present.
    theme->hide_antennae = show_antennae ? !cJSON_IsTrue(show_antennae) : (head != NULL);

    strlcpy(theme->info.id, id, sizeof(theme->info.id));
    // Avoid cutting a UTF-8 character when a package supplies a long display name.
    strlcpy(theme->info.name, strlen(name) < sizeof(theme->info.name) ? name : id, sizeof(theme->info.name));
    char path[THEME_PATH_CAPACITY];
    esp_err_t err = package_file(root, id, background, path, THEME_PNG_MAX);
    if (err != ESP_OK) {
        return err;
    }
    if (metadata_only) {
        if (head) {
            err = package_file(root, id, head, path, THEME_PNG_MAX);
        }
        if (err == ESP_OK && launcher_header) {
            err = package_file(root, id, launcher_header, path, THEME_PNG_MAX);
        }
        return err;
    }
    err = allocate_background(theme, width, height);
    if (err != ESP_OK) {
        return err;
    }
    err = load_png(path, THEME_ASSET_BACKGROUND, theme, NULL);
    if (err == ESP_OK) {
        err = load_optional_asset(root, id, head, THEME_ASSET_HEAD_ATTACHMENT,
                                  LOBSTER_ATTACHMENT_WIDTH * LOBSTER_ATTACHMENT_HEIGHT * LOBSTER_ATTACHMENT_CHANNELS,
                                  &theme->head_attachment, theme, path);
    }
    if (err == ESP_OK && launcher_header) {
        err = package_file(root, id, launcher_header, path, THEME_PNG_MAX);
        if (err == ESP_OK) {
            theme_decode_ctx_t decode_ctx = {
                .panel_w = width,
                .panel_h = height,
            };
            err = allocate_launcher_header(theme, width, height, &decode_ctx.header_scaled);
            if (err == ESP_OK) {
                err = load_png(path, THEME_ASSET_LAUNCHER_HEADER, theme, &decode_ctx);
            }
        }
    }
    return err;
}

static int compare_theme_id(const void *left, const void *right)
{
    const system_ui_theme_info_t *a = left, *b = right;
    return strcmp(a->id, b->id);
}

static esp_err_t scan_themes(claw_path_root_t root, system_ui_theme_info_t **items, size_t *count, size_t *capacity)
{
    char path[THEME_PATH_CAPACITY];
    esp_err_t err = claw_paths_join(root, "themes", path, sizeof(path));
    if (err != ESP_OK) {
        return err == ESP_ERR_INVALID_STATE ? ESP_OK : err;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        return errno == ENOENT ? ESP_OK : ESP_FAIL;
    }
    size_t first = *count;
    while (true) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            err = errno ? ESP_FAIL : ESP_OK;
            break;
        }
        const char *id = entry->d_name;
        if (!system_ui_theme_id_valid(id) || !strcmp(id, SYSTEM_UI_THEME_ID_CLASSIC) || !strcmp(id, SYSTEM_UI_THEME_ID_CLOCK)) {
            continue;
        }
        // Match loading precedence even if the SYSTEM manifest itself is malformed.
        if (root == CLAW_PATH_DATA && package_file(CLAW_PATH_SYSTEM, id, THEME_MANIFEST, path, THEME_MANIFEST_MAX) != ESP_ERR_NOT_FOUND) {
            continue;
        }
        if (package_file(root, id, THEME_MANIFEST, path, THEME_MANIFEST_MAX) != ESP_OK) {
            continue;
        }
        system_ui_home_theme_t scene = {0};
        cJSON *manifest = NULL;
        err = read_manifest(path, &manifest);
        if (err == ESP_OK) {
            err = load_scene(root, id, manifest, 0, 0, &scene, true);
            cJSON_Delete(manifest);
            manifest = NULL;
        }
        if (err == ESP_ERR_NO_MEM) {
            break;
        }
        if (err != ESP_OK) {
            continue;
        }
        if (*count == *capacity) {
            size_t next = *capacity * 2;
            system_ui_theme_info_t *grown = realloc(*items, next * sizeof(**items));
            if (!grown) {
                err = ESP_ERR_NO_MEM;
                break;
            }
            *items = grown;
            *capacity = next;
        }
        (*items)[(*count)++] = scene.info;
    }
    closedir(dir);
    qsort(*items + first, *count - first, sizeof(**items), compare_theme_id);
    return err;
}

esp_err_t system_ui_scene_append_themes(system_ui_theme_info_t **items, size_t *count)
{
    size_t capacity = *count;
    esp_err_t err = scan_themes(CLAW_PATH_SYSTEM, items, count, &capacity);
    return err == ESP_OK ? scan_themes(CLAW_PATH_DATA, items, count, &capacity) : err;
}

esp_err_t system_ui_scene_load(const char *id, uint32_t width, uint32_t height, system_ui_home_theme_t *out)
{
    // Resolve the manifest once; never mix resources from different roots.
    char path[THEME_PATH_CAPACITY];
    claw_path_root_t root = CLAW_PATH_SYSTEM;
    esp_err_t err = package_file(root, id, THEME_MANIFEST, path, THEME_MANIFEST_MAX);
    if (err == ESP_ERR_NOT_FOUND) {
        root = CLAW_PATH_DATA;
        err = package_file(root, id, THEME_MANIFEST, path, THEME_MANIFEST_MAX);
    }
    if (err != ESP_OK) {
        return err;
    }
    cJSON *manifest = NULL;
    err = read_manifest(path, &manifest);
    if (err == ESP_OK) {
        err = load_scene(root, id, manifest, width, height, out, false);
        cJSON_Delete(manifest);
        manifest = NULL;
    }
    if (err != ESP_OK) {
        system_ui_home_theme_release(out);
    }
    return err;
}
