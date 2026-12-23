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
#define THEME_RGB_CHANNELS 3
#define THEME_BACKGROUND_MAX_BYTES (1280U * 1024U)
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

// Keep allocations in the caller so libpng's longjmp cannot bypass cleanup.
static esp_err_t decode_png(FILE *file, png_structp png, png_infop info, uint8_t *row, bool attachment,
                            system_ui_home_theme_t *theme)
{
    if (setjmp(png_jmpbuf(png))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    unsigned width = attachment ? LOBSTER_ATTACHMENT_WIDTH : LOBSTER_BACKGROUND_SIDE;
    unsigned height = attachment ? LOBSTER_ATTACHMENT_HEIGHT : LOBSTER_BACKGROUND_SIDE;
    png_init_io(png, file);
    png_set_user_limits(png, width, height);
    png_set_crc_action(png, PNG_CRC_ERROR_QUIT, PNG_CRC_ERROR_QUIT);
    png_set_keep_unknown_chunks(png, PNG_HANDLE_CHUNK_NEVER, NULL, -1);
    png_read_info(png, info);
    if (png_get_image_width(png, info) != width || png_get_image_height(png, info) != height ||
            png_get_bit_depth(png, info) != 8 || png_get_interlace_type(png, info) != PNG_INTERLACE_NONE ||
            png_get_color_type(png, info) != (attachment ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB)) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned y = 0; y < height; ++y) {
        if (attachment) {
            png_read_row(png, theme->head_attachment + y * width * LOBSTER_ATTACHMENT_CHANNELS, NULL);
        } else {
            png_read_row(png, row, NULL);
            store_background_row(theme, y, row);
        }
    }
    png_read_end(png, NULL);
    return ESP_OK;
}

static esp_err_t load_png(const char *path, bool attachment, system_ui_home_theme_t *theme)
{
    FILE *file = fopen(path, "rb");
    if (!file) {
        return ESP_FAIL;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    uint8_t *row = attachment ? NULL : malloc(LOBSTER_BACKGROUND_SIDE * THEME_RGB_CHANNELS);
    esp_err_t err = ESP_ERR_NO_MEM;
    if (info && (attachment || row)) {
        err = decode_png(file, png, info, row, attachment, theme);
    }
    free(row);
    row = NULL;
    png_destroy_read_struct(&png, &info, NULL);
    fclose(file);
    return err;
}

static esp_err_t load_scene(claw_path_root_t root, const char *id, const cJSON *manifest, uint32_t width, uint32_t height,
                            system_ui_home_theme_t *theme, bool metadata_only)
{
    const cJSON *palette = cJSON_GetObjectItemCaseSensitive(manifest, "palette");
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(manifest, "assets");
    const char *package_id = string_field(manifest, "id");
    const char *name = string_field(manifest, "name");
    const char *layout = string_field(manifest, "template");
    const char *background = string_field(assets, "background");
    const char *head = string_field(assets, "head_attachment");
    if (cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(manifest, "version")) != THEME_VERSION ||
            !package_id || strcmp(package_id, id) || !name || !*name || !layout || strcmp(layout, "scene") ||
            !read_color(palette, "text", &theme->text) || !read_color(palette, "muted", &theme->muted) ||
            !valid_png_name(background) || (cJSON_HasObjectItem(assets, "head_attachment") && !valid_png_name(head))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cJSON_HasObjectItem(palette, "background") && !read_color(palette, "background", &theme->backdrop)) {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(theme->info.id, id, sizeof(theme->info.id));
    // Avoid cutting a UTF-8 character when a package supplies a long display name.
    strlcpy(theme->info.name, strlen(name) < sizeof(theme->info.name) ? name : id, sizeof(theme->info.name));
    char path[THEME_PATH_CAPACITY];
    esp_err_t err = package_file(root, id, background, path, THEME_PNG_MAX);
    if (err != ESP_OK) {
        return err;
    }
    if (metadata_only) {
        return head ? package_file(root, id, head, path, THEME_PNG_MAX) : ESP_OK;
    }
    err = allocate_background(theme, width, height);
    if (err != ESP_OK) {
        return err;
    }
    err = load_png(path, false, theme);
    if (err != ESP_OK || !head) {
        return err;
    }
    err = package_file(root, id, head, path, THEME_PNG_MAX);
    if (err != ESP_OK) {
        return err;
    }
    theme->head_attachment = heap_caps_malloc(LOBSTER_ATTACHMENT_WIDTH * LOBSTER_ATTACHMENT_HEIGHT * LOBSTER_ATTACHMENT_CHANNELS,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return theme->head_attachment ? load_png(path, true, theme) : ESP_ERR_NO_MEM;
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
