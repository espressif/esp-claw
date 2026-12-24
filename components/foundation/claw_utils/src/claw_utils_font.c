/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_utils_font.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_paths.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#else
#include <pthread.h>
#endif

#define CLAW_FONT_CACHE_SLOTS 4
#define CLAW_FONT_PATH_MAX    256

typedef struct {
    char *path;
    uint8_t *bytes;
    size_t size;
    size_t refs;
} font_cache_slot_t;

static font_cache_slot_t s_cache[CLAW_FONT_CACHE_SLOTS];

#ifdef ESP_PLATFORM
static portMUX_TYPE s_cache_mux = portMUX_INITIALIZER_UNLOCKED;

static void cache_lock(void)
{
    portENTER_CRITICAL(&s_cache_mux);
}

static void cache_unlock(void)
{
    portEXIT_CRITICAL(&s_cache_mux);
}

static uint8_t *alloc_font_bytes(size_t size)
{
    uint8_t *data = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) {
        data = heap_caps_malloc(size, MALLOC_CAP_8BIT);
    }
    return data;
}

static void free_font_bytes(void *ptr)
{
    heap_caps_free(ptr);
}
#else
static pthread_mutex_t s_cache_mutex = PTHREAD_MUTEX_INITIALIZER;

static void cache_lock(void)
{
    pthread_mutex_lock(&s_cache_mutex);
}

static void cache_unlock(void)
{
    pthread_mutex_unlock(&s_cache_mutex);
}

static uint8_t *alloc_font_bytes(size_t size)
{
    return malloc(size);
}

static void free_font_bytes(void *ptr)
{
    free(ptr);
}
#endif

static const char *skip_fs_prefix(const char *path)
{
    if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) && path[1] == ':') {
        path += 2;
    }
    while (*path == '/' || *path == '\\') {
        ++path;
    }
    return path;
}

static bool path_has_parent_ref(const char *path)
{
    for (const char *p = path; *p; ++p) {
        if ((p[0] == '.' && p[1] == '.' && (p[2] == '\0' || p[2] == '/' || p[2] == '\\')) &&
                (p == path || p[-1] == '/' || p[-1] == '\\')) {
            return true;
        }
    }
    return false;
}

static esp_err_t read_font_file(const char *vfs_path, uint8_t **out_bytes, size_t *out_size)
{
    FILE *fp = fopen(vfs_path, "rb");
    if (!fp) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : (errno == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL);
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return ESP_FAIL;
    }
    long file_size = ftell(fp);
    if (file_size < 0) {
        fclose(fp);
        return ESP_FAIL;
    }
    if (file_size == 0) {
        fclose(fp);
        return ESP_ERR_INVALID_SIZE;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return ESP_FAIL;
    }
    uint8_t *bytes = alloc_font_bytes((size_t)file_size);
    if (!bytes) {
        fclose(fp);
        return ESP_ERR_NO_MEM;
    }
    size_t read_len = fread(bytes, 1, (size_t)file_size, fp);
    fclose(fp);
    if (read_len != (size_t)file_size) {
        free_font_bytes(bytes);
        bytes = NULL;
        return ESP_FAIL;
    }
    *out_bytes = bytes;
    *out_size = (size_t)file_size;
    return ESP_OK;
}

static font_cache_slot_t *cache_find_locked(const char *rel)
{
    for (size_t i = 0; i < CLAW_FONT_CACHE_SLOTS; ++i) {
        if (s_cache[i].refs > 0 && strcmp(s_cache[i].path, rel) == 0) {
            return &s_cache[i];
        }
    }
    return NULL;
}

static esp_err_t acquire_from_data(const char *rel, claw_utils_font_t *out)
{
    char vfs_path[CLAW_FONT_PATH_MAX];
    esp_err_t err = claw_paths_join(CLAW_PATH_DATA, rel, vfs_path, sizeof(vfs_path));
    if (err != ESP_OK) {
        return err;
    }
    uint8_t *bytes = NULL;
    size_t size = 0;
    err = read_font_file(vfs_path, &bytes, &size);
    if (err == ESP_OK) {
        *out = (claw_utils_font_t) {
            .bytes = bytes,
            .size = size,
        };
    }
    return err;
}

static esp_err_t acquire_from_system(const char *rel, claw_utils_font_t *out)
{
    cache_lock();
    font_cache_slot_t *slot = cache_find_locked(rel);
    if (slot) {
        ++slot->refs;
        *out = (claw_utils_font_t) {
            .bytes = slot->bytes,
            .size = slot->size,
        };
        cache_unlock();
        return ESP_OK;
    }
    cache_unlock();

    char vfs_path[CLAW_FONT_PATH_MAX];
    esp_err_t err = claw_paths_join(CLAW_PATH_SYSTEM, rel, vfs_path, sizeof(vfs_path));
    if (err != ESP_OK) {
        return err;
    }
    uint8_t *bytes = NULL;
    size_t size = 0;
    err = read_font_file(vfs_path, &bytes, &size);
    if (err != ESP_OK) {
        return err;
    }

    char *dup_path = strdup(rel);
    bool stored = false;
    bool reused = false;
    cache_lock();
    slot = cache_find_locked(rel);
    if (slot) {
        ++slot->refs;
        *out = (claw_utils_font_t) {
            .bytes = slot->bytes,
            .size = slot->size,
        };
        reused = true;
    } else if (dup_path) {
        for (size_t i = 0; i < CLAW_FONT_CACHE_SLOTS; ++i) {
            if (s_cache[i].refs == 0) {
                s_cache[i] = (font_cache_slot_t) {
                    .path = dup_path,
                    .bytes = bytes,
                    .size = size,
                    .refs = 1,
                };
                *out = (claw_utils_font_t) {
                    .bytes = bytes,
                    .size = size,
                };
                stored = true;
                break;
            }
        }
    }
    cache_unlock();

    if (reused) {
        free(dup_path);
        free_font_bytes(bytes);
        return ESP_OK;
    }
    if (!stored) {
        free(dup_path);
        *out = (claw_utils_font_t) {
            .bytes = bytes,
            .size = size,
        };
    }
    return ESP_OK;
}

esp_err_t claw_utils_font_acquire(const char *path, claw_font_priority_t priority, claw_utils_font_t *out)
{
    if (!path || !out || (priority != CLAW_FONT_SYSTEM_FIRST && priority != CLAW_FONT_DATA_FIRST)) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (claw_utils_font_t) {
        0
    };
    const char *rel = skip_fs_prefix(path);
    if (!rel[0] || path_has_parent_ref(rel)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(rel) >= CLAW_FONT_PATH_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (priority == CLAW_FONT_DATA_FIRST) {
        esp_err_t err = acquire_from_data(rel, out);
        if (err != ESP_ERR_NOT_FOUND) {
            return err;
        }
        return acquire_from_system(rel, out);
    }

    esp_err_t err = acquire_from_system(rel, out);
    if (err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    return acquire_from_data(rel, out);
}

void claw_utils_font_release(claw_utils_font_t *font)
{
    if (!font || !font->bytes) {
        return;
    }

    bool cached = false;
    uint8_t *free_bytes = NULL;
    char *free_path = NULL;
    cache_lock();
    for (size_t i = 0; i < CLAW_FONT_CACHE_SLOTS; ++i) {
        if (s_cache[i].refs > 0 && s_cache[i].bytes == font->bytes) {
            cached = true;
            if (--s_cache[i].refs == 0) {
                free_bytes = s_cache[i].bytes;
                free_path = s_cache[i].path;
                s_cache[i] = (font_cache_slot_t) {
                    0
                };
            }
            break;
        }
    }
    cache_unlock();

    if (!cached) {
        free_font_bytes((void *)font->bytes);
    } else {
        free_font_bytes(free_bytes);
        free(free_path);
    }
    *font = (claw_utils_font_t) {
        0
    };
}
