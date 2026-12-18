/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Stream oversized values into quota-accounted temporary files, then publish.
#include "claw_lua_result.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "claw_utils_file.h"
#include "cJSON.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define RESULT_NAME_PREFIX "lua-"
#define RESULT_NAME_BYTES 32

typedef struct result_file_t {
    char *path;
    char *principal;
    uint64_t session_id;
    size_t bytes;
    int64_t expires_us;
    bool published;
    struct result_file_t *next;
} result_file_t;

struct claw_lua_result_store_t {
    SemaphoreHandle_t mutex;
    char *directory;
    size_t max_result;
    size_t quota;
    size_t used;
    uint32_t ttl_seconds;
    result_file_t *files;
};

struct claw_lua_result_sink_t {
    claw_lua_result_store_handle_t store;
    result_file_t *record;
    FILE *file;
    char *buffer;
    size_t length;
    size_t capacity;
    size_t inline_limit;
    bool failed;
    bool transferred;
    bool owns_file;
};

static void result_file_free(result_file_t *file)
{
    free(file->path);
    free(file->principal);
    free(file);
}

static void result_prune_locked(claw_lua_result_store_handle_t store)
{
    int64_t now = esp_timer_get_time();
    result_file_t **cursor = &store->files;
    while (*cursor) {
        result_file_t *file = *cursor;
        if (file->published && now >= file->expires_us && (!unlink(file->path) || errno == ENOENT)) {
            *cursor = file->next;
            store->used -= file->bytes;
            result_file_free(file);
        } else {
            cursor = &file->next;
        }
    }
}

static bool result_is_owned_name(const char *name)
{
    if (strncmp(name, RESULT_NAME_PREFIX, 4) || strlen(name) != 25) {
        return false;
    }
    for (size_t i = 4; i < 20; ++i) {
        if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'a' && name[i] <= 'f'))) {
            return false;
        }
    }
    return !strcmp(name + 20, ".json") || !strcmp(name + 20, ".part");
}

static char *result_join(const char *directory, const char *name)
{
    size_t length = strlen(directory) + strlen(name) + 2;
    char *path = malloc(length);
    if (path) {
        snprintf(path, length, "%s/%s", directory, name);
    }
    return path;
}

static esp_err_t result_ensure_directory(const char *path)
{
    struct stat info;
    // FATFS mount roots already exist, but mkdir(root) returns EINVAL rather
    // than EEXIST. Inspect existing paths before attempting to create them.
    if (stat(path, &info) == 0) {
        return S_ISDIR(info.st_mode) ? ESP_OK : ESP_FAIL;
    }
    if (errno != ENOENT) {
        return ESP_FAIL;
    }
    if (mkdir(path, 0700) == 0) {
        return ESP_OK;
    }
    // Another creator may have won the race; a regular file is never valid.
    return errno == EEXIST && stat(path, &info) == 0 && S_ISDIR(info.st_mode) ? ESP_OK : ESP_FAIL;
}

static esp_err_t result_prepare_directory(const char *directory)
{
    char *path = strdup(directory);
    if (!path) {
        return ESP_ERR_NO_MEM;
    }
    for (char *p = path + 1; *p; ++p) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        esp_err_t err = result_ensure_directory(path);
        if (err != ESP_OK) {
            free(path);
            return err;
        }
        *p = '/';
    }
    esp_err_t err = result_ensure_directory(path);
    free(path);
    if (err != ESP_OK) {
        return err;
    }
    DIR *dir = opendir(directory);
    if (!dir) {
        return ESP_FAIL;
    }
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!result_is_owned_name(entry->d_name)) {
            continue;
        }
        char *owned = result_join(directory, entry->d_name);
        if (!owned) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        if (unlink(owned) && errno != ENOENT) {
            err = ESP_FAIL;
        }
        free(owned);
        if (err != ESP_OK) {
            break;
        }
    }
    closedir(dir);
    return err;
}

esp_err_t claw_lua_result_store_create(const claw_lua_runtime_config_t *config, claw_lua_result_store_handle_t *out)
{
    *out = NULL;
    claw_lua_result_store_handle_t store = calloc(1, sizeof(*store));
    if (!store) {
        return ESP_ERR_NO_MEM;
    }
    store->directory = strdup(config->results_dir);
    store->max_result = config->max_result_bytes;
    store->quota = config->result_storage_bytes;
    store->ttl_seconds = config->result_ttl_seconds;
    store->mutex = store->directory ? xSemaphoreCreateMutex() : NULL;
    if (!store->mutex) {
        free(store->directory); free(store); return ESP_ERR_NO_MEM;
    }
    esp_err_t err = result_prepare_directory(store->directory);
    if (err != ESP_OK) {
        claw_lua_result_store_delete(store);
        return err;
    }
    *out = store;
    return ESP_OK;
}

void claw_lua_result_store_delete(claw_lua_result_store_handle_t store)
{
    if (!store) {
        return;
    }
    result_file_t *file = store->files;
    while (file) {
        result_file_t *next = file->next;
        unlink(file->path);
        result_file_free(file);
        file = next;
    }
    vSemaphoreDelete(store->mutex);
    free(store->directory);
    free(store);
}

esp_err_t claw_lua_result_sink_create(claw_lua_result_store_handle_t store, size_t inline_limit,
                                      const claw_execution_context_t *owner, claw_lua_result_sink_handle_t *out)
{
    *out = NULL;
    claw_lua_result_sink_handle_t sink = calloc(1, sizeof(*sink));
    if (!sink) {
        return ESP_ERR_NO_MEM;
    }
    sink->store = store;
    sink->inline_limit = inline_limit;
    sink->record = calloc(1, sizeof(*sink->record));
    if (sink->record) {
        sink->record->principal = strdup(owner->principal);
        sink->record->session_id = owner->session_id;
    }
    if (!sink->record || !sink->record->principal) {
        claw_lua_result_sink_delete(sink);
        return ESP_ERR_NO_MEM;
    }
    *out = sink;
    return ESP_OK;
}

static bool result_reserve(claw_lua_result_sink_handle_t sink, size_t bytes)
{
    claw_lua_result_store_handle_t store = sink->store;
    xSemaphoreTake(store->mutex, portMAX_DELAY);
    result_prune_locked(store);
    bool fits = bytes <= store->quota - store->used;
    if (fits) {
        store->used += bytes;
        sink->record->bytes += bytes;
    }
    xSemaphoreGive(store->mutex);
    return fits;
}

static bool result_spill(claw_lua_result_sink_handle_t sink)
{
    char name[RESULT_NAME_BYTES];
    snprintf(name, sizeof(name), RESULT_NAME_PREFIX "%08lx%08lx.part",
             (unsigned long)esp_random(), (unsigned long)esp_random());
    sink->record->path = result_join(sink->store->directory, name);
    if (!sink->record->path) {
        return false;
    }
    sink->file = claw_utils_file_create_exclusive(sink->record->path);
    if (!sink->file) {
        return false;
    }
    sink->owns_file = true;
    if (!result_reserve(sink, sink->length)) {
        return false;
    }
    if (sink->length && fwrite(sink->buffer, 1, sink->length, sink->file) != sink->length) {
        return false;
    }
    free(sink->buffer);
    sink->buffer = NULL;
    sink->capacity = 0;
    return true;
}

bool claw_lua_result_write(void *ctx, const char *data, size_t length)
{
    claw_lua_result_sink_handle_t sink = ctx;
    if (sink->failed || length > sink->store->max_result - sink->length) {
        sink->failed = true;
        return false;
    }
    if (!sink->file && sink->length + length > sink->inline_limit && !result_spill(sink)) {
        sink->failed = true;
        return false;
    }
    if (sink->file) {
        if (!result_reserve(sink, length) || fwrite(data, 1, length, sink->file) != length) {
            sink->failed = true;
            return false;
        }
    } else {
        size_t needed = sink->length + length + 1;
        if (needed > sink->capacity) {
            size_t capacity = sink->capacity ? sink->capacity * 2 : 256;
            if (capacity < needed) {
                capacity = needed;
            }
            if (capacity > sink->inline_limit + 1) {
                capacity = sink->inline_limit + 1;
            }
            char *buffer = realloc(sink->buffer, capacity);
            if (!buffer) {
                sink->failed = true;
                return false;
            }
            sink->buffer = buffer;
            sink->capacity = capacity;
        }
        memcpy(sink->buffer + sink->length, data, length);
        sink->buffer[sink->length + length] = '\0';
    }
    sink->length += length;
    return true;
}

esp_err_t claw_lua_result_finish(claw_lua_result_sink_handle_t sink, char **value_json, char **reference_json)
{
    *value_json = NULL;
    *reference_json = NULL;
    if (sink->failed || sink->transferred) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!sink->file) {
        *value_json = sink->buffer;
        sink->buffer = NULL;
        sink->transferred = true;
        return *value_json ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    bool ok = fflush(sink->file) == 0 && fsync(fileno(sink->file)) == 0;
    if (fclose(sink->file)) {
        ok = false;
    }
    sink->file = NULL;
    if (!ok) {
        return ESP_FAIL;
    }
    char *published = strdup(sink->record->path);
    if (!published) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(published + strlen(published) - 4, "json", 4);
    if (rename(sink->record->path, published)) {
        free(published);
        return ESP_FAIL;
    }
    free(sink->record->path);
    sink->record->path = published;
    cJSON *reference = cJSON_CreateObject();
    if (!reference) {
        return ESP_ERR_NO_MEM;
    }
    ok = cJSON_AddStringToObject(reference, "path", published) &&
         cJSON_AddStringToObject(reference, "format", "json") &&
         cJSON_AddNumberToObject(reference, "bytes", (double)sink->length) &&
         cJSON_AddNumberToObject(reference, "expires_after_seconds", sink->store->ttl_seconds) &&
         cJSON_AddStringToObject(reference, "lifetime", "runtime");
    if (ok) {
        *reference_json = cJSON_PrintUnformatted(reference);
    }
    cJSON_Delete(reference);
    if (!*reference_json) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(sink->store->mutex, portMAX_DELAY);
    sink->record->published = true;
    sink->record->expires_us = esp_timer_get_time() + (int64_t)sink->store->ttl_seconds * 1000000;
    sink->record->next = sink->store->files;
    sink->store->files = sink->record;
    sink->record = NULL;
    xSemaphoreGive(sink->store->mutex);
    sink->transferred = true;
    return ESP_OK;
}

void claw_lua_result_sink_delete(claw_lua_result_sink_handle_t sink)
{
    if (!sink) {
        return;
    }
    if (sink->file) {
        fclose(sink->file);
    }
    if (sink->record) {
        if (sink->record->path && sink->owns_file) {
            unlink(sink->record->path);
        }
        xSemaphoreTake(sink->store->mutex, portMAX_DELAY);
        sink->store->used -= sink->record->bytes;
        xSemaphoreGive(sink->store->mutex);
        result_file_free(sink->record);
    }
    free(sink->buffer);
    free(sink);
}

bool claw_lua_result_path_owned(claw_lua_result_store_handle_t store, const char *path,
                                const claw_execution_context_t *owner)
{
    bool found = false;
    xSemaphoreTake(store->mutex, portMAX_DELAY);
    result_prune_locked(store);
    for (result_file_t *file = store->files; file; file = file->next) {
        if (strcmp(file->path, path)) {
            continue;
        }
        found = (owner->source != CLAW_EXECUTION_MODEL && owner->source != CLAW_EXECUTION_MCP) ||
                (owner->session_id == file->session_id && !strcmp(owner->principal, file->principal));
        break;
    }
    xSemaphoreGive(store->mutex);
    return found;
}
