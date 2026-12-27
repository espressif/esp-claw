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
#include <sys/stat.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#else
#include <pthread.h>
#endif

#define CLAW_FONT_CACHE_SLOTS 4
#define CLAW_FONT_PATH_MAX    256
#define CLAW_FONT_MAX_BYTES   (16 * 1024 * 1024)

typedef struct {
    char *path;
    uint8_t *bytes;
    size_t size;
    time_t mtime;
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

static bool is_sep(char ch)
{
    return ch == '/' || ch == '\\';
}

/* Collapse redundant separators and "." segments, and reject ".." traversal. */
static esp_err_t normalize_path(const char *src, char *out, size_t out_size)
{
    size_t raw_len = strlen(src);
    if (raw_len == 0 || is_sep(src[raw_len - 1])) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t out_len = 0;
    bool has_seg = false;
    const char *p = src;

    if (is_sep(src[0])) {
        if (out_size < 2) {
            return ESP_ERR_INVALID_SIZE;
        }
        out[out_len++] = '/';
    }

    while (*p) {
        while (is_sep(*p)) {
            ++p;
        }
        if (!*p) {
            break;
        }
        const char *seg_start = p;
        while (*p && !is_sep(*p)) {
            ++p;
        }
        size_t seg_len = (size_t)(p - seg_start);
        if (seg_len == 1 && seg_start[0] == '.') {
            continue;
        }
        if (seg_len == 2 && seg_start[0] == '.' && seg_start[1] == '.') {
            return ESP_ERR_INVALID_ARG;
        }
        size_t need = (has_seg ? 1 : 0) + seg_len;
        if (out_len + need >= out_size) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (has_seg) {
            out[out_len++] = '/';
        }
        memcpy(out + out_len, seg_start, seg_len);
        out_len += seg_len;
        has_seg = true;
    }
    if (!has_seg) {
        return ESP_ERR_INVALID_ARG;
    }
    out[out_len] = '\0';
    return ESP_OK;
}

static esp_err_t read_font_file(const char *vfs_path, uint8_t **out_bytes, size_t *out_size)
{
    FILE *fp = fopen(vfs_path, "rb");
    if (!fp) {
        if (errno == ENOENT || errno == ENOTDIR) {
            return ESP_ERR_NOT_FOUND;
        }
        return errno == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;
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
    if (file_size == 0 || (size_t)file_size > CLAW_FONT_MAX_BYTES) {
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
    bool read_ok = (read_len == (size_t)file_size && fgetc(fp) == EOF && !ferror(fp));
    fclose(fp);
    if (!read_ok) {
        free_font_bytes(bytes);
        bytes = NULL;
        return ESP_FAIL;
    }
    *out_bytes = bytes;
    *out_size = (size_t)file_size;
    return ESP_OK;
}

static font_cache_slot_t *cache_find_locked(const char *vfs_path, size_t size, time_t mtime)
{
    for (size_t i = 0; i < CLAW_FONT_CACHE_SLOTS; ++i) {
        if (s_cache[i].refs > 0 && s_cache[i].size == size && s_cache[i].mtime == mtime &&
                strcmp(s_cache[i].path, vfs_path) == 0) {
            return &s_cache[i];
        }
    }
    return NULL;
}

/* Match active cache entries by normalized VFS path, size, and mtime to avoid stale overwrites. */
static esp_err_t acquire_vfs_cached(const char *vfs_path, claw_utils_font_t *out)
{
    struct stat st;
    if (stat(vfs_path, &st) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            return ESP_ERR_NOT_FOUND;
        }
        return errno == ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL;
    }
    if (!S_ISREG(st.st_mode)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (st.st_size < 0) {
        return ESP_FAIL;
    }
    if (st.st_size == 0 || (uint64_t)st.st_size > CLAW_FONT_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t expected_size = (size_t)st.st_size;
    cache_lock();
    font_cache_slot_t *slot = cache_find_locked(vfs_path, expected_size, st.st_mtime);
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

    uint8_t *bytes = NULL;
    size_t size = 0;
    esp_err_t err = read_font_file(vfs_path, &bytes, &size);
    if (err != ESP_OK) {
        return err;
    }

    /* Skip caching if the file changed between stat() and read_font_file(). */
    struct stat st_after;
    bool cacheable = (size == expected_size && stat(vfs_path, &st_after) == 0 &&
                      S_ISREG(st_after.st_mode) && st_after.st_size == st.st_size &&
                      st_after.st_mtime == st.st_mtime);
    if (!cacheable) {
        *out = (claw_utils_font_t) {
            .bytes = bytes,
            .size = size,
        };
        return ESP_OK;
    }

    char *dup_path = strdup(vfs_path);
    bool stored = false;
    bool reused = false;
    cache_lock();
    slot = cache_find_locked(vfs_path, size, st.st_mtime);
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
                    .mtime = st.st_mtime,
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
        dup_path = NULL;
        free_font_bytes(bytes);
        bytes = NULL;
        return ESP_OK;
    }
    if (!stored) {
        free(dup_path);
        dup_path = NULL;
        *out = (claw_utils_font_t) {
            .bytes = bytes,
            .size = size,
        };
    }
    return ESP_OK;
}

esp_err_t claw_utils_font_acquire(const char *path, claw_utils_font_t *out)
{
    if (!path || !path[0] || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (claw_utils_font_t) {
        0
    };

    char vfs_path[CLAW_FONT_PATH_MAX];
    esp_err_t err = normalize_path(path, vfs_path, sizeof(vfs_path));
    if (err != ESP_OK) {
        return err;
    }
    return acquire_vfs_cached(vfs_path, out);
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
        free_bytes = NULL;
        free(free_path);
        free_path = NULL;
    }
    *font = (claw_utils_font_t) {
        0
    };
}
