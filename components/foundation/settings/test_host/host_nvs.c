/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "nvs.h"
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef struct {
    unsigned space;
    char *key;
    void *data;
    size_t size;
    bool blob;
} entry_t;
static entry_t entries[256];
static char spaces[8][16];
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static char failed_key[16];
static bool fail_commit;
static unsigned writes;
static entry_t *find(unsigned space, const char *key, bool create)
{
    for (size_t i = 0; i < 256; ++i) {
        if (entries[i].key && entries[i].space == space && !strcmp(entries[i].key, key)) {
            return &entries[i];
        }
    }
    if (create) {
        for (size_t i = 0; i < 256; ++i) {
            if (!entries[i].key) {
                entries[i].space = space; entries[i].key = strdup(key); assert(entries[i].key); return &entries[i];
            }
        }
    }
    return NULL;
}

void host_nvs_reset(void)
{
    for (size_t i = 0; i < 256; ++i) {
        free(entries[i].key);
        free(entries[i].data);
    }
    memset(entries, 0, sizeof(entries)); memset(spaces, 0, sizeof(spaces));
    failed_key[0] = 0; fail_commit = false; writes = 0;
}

void host_nvs_fail_write(const char *key)
{
    pthread_mutex_lock(&mutex);
    strcpy(failed_key, key);
    pthread_mutex_unlock(&mutex);
}

void host_nvs_fail_commit(void)
{
    pthread_mutex_lock(&mutex);
    fail_commit = true;
    pthread_mutex_unlock(&mutex);
}

unsigned host_nvs_writes(void)
{
    pthread_mutex_lock(&mutex);
    unsigned value = writes;
    pthread_mutex_unlock(&mutex);
    return value;
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    (void)mode;
    pthread_mutex_lock(&mutex);
    for (unsigned i = 0; i < 8; ++i) {
        if (!spaces[i][0] || !strcmp(spaces[i], name)) {
            strcpy(spaces[i], name); *out = i + 1; pthread_mutex_unlock(&mutex); return ESP_OK;
        }
    }
    pthread_mutex_unlock(&mutex); return ESP_ERR_NO_MEM;
}

void nvs_close(nvs_handle_t handle)
{
    (void)handle;
}

static esp_err_t get(nvs_handle_t handle, const char *key, void *out, size_t *size, bool blob)
{
    pthread_mutex_lock(&mutex);
    entry_t *entry = find(handle, key, false);
    esp_err_t err = !entry ? ESP_ERR_NVS_NOT_FOUND : entry->blob != blob ? ESP_ERR_NVS_TYPE_MISMATCH : ESP_OK;
    if (err == ESP_OK) {
        if (out && *size < entry->size) {
            err = ESP_ERR_NVS_INVALID_LENGTH;
        } else if (out) {
            memcpy(out, entry->data, entry->size);
        }
        *size = entry->size;
    }
    pthread_mutex_unlock(&mutex); return err;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *size)
{
    return get(handle, key, out, size, false);
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *size)
{
    return get(handle, key, out, size, true);
}

static esp_err_t set(nvs_handle_t handle, const char *key, const void *data, size_t size, bool blob)
{
    pthread_mutex_lock(&mutex);
    if (!strcmp(failed_key, key)) {
        failed_key[0] = 0;
        pthread_mutex_unlock(&mutex);
        return ESP_FAIL;
    }
    entry_t *entry = find(handle, key, true); assert(entry);
    void *copy = malloc(size); assert(copy); memcpy(copy, data, size);
    free(entry->data); entry->data = copy; entry->size = size; entry->blob = blob; ++writes;
    pthread_mutex_unlock(&mutex); return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *text)
{
    return set(handle, key, text, strlen(text) + 1, false);
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size)
{
    return set(handle, key, data, size, true);
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    pthread_mutex_lock(&mutex);
    entry_t *entry = find(handle, key, false);
    if (entry) {
        free(entry->key);
        free(entry->data);
        memset(entry, 0, sizeof(*entry));
        ++writes;
    }
    pthread_mutex_unlock(&mutex); return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle; pthread_mutex_lock(&mutex);
    bool failed = fail_commit; fail_commit = false;
    pthread_mutex_unlock(&mutex); return failed ? ESP_FAIL : ESP_OK;
}
