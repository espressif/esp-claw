/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "test_mocks.h"

#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "nvs.h"

typedef struct {
    nvs_handle_t space;
    char *key;
    void *data;
    size_t size;
    bool blob;
} mock_nvs_entry_t;

static mock_nvs_entry_t s_entries[256];
static char s_spaces[8][16];
static pthread_mutex_t s_mutex = PTHREAD_MUTEX_INITIALIZER;
static char s_failed_key[16];
static bool s_fail_commit;
static bool s_nvs_active;
static unsigned s_writes;

esp_err_t __real_nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out);
void __real_nvs_close(nvs_handle_t handle);
esp_err_t __real_nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *size);
esp_err_t __real_nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *size);
esp_err_t __real_nvs_set_str(nvs_handle_t handle, const char *key, const char *text);
esp_err_t __real_nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size);
esp_err_t __real_nvs_erase_key(nvs_handle_t handle, const char *key);
esp_err_t __real_nvs_commit(nvs_handle_t handle);

static mock_nvs_entry_t *find_entry(nvs_handle_t space, const char *key, bool create)
{
    for (size_t i = 0; i < 256; ++i) {
        if (s_entries[i].key && s_entries[i].space == space && strcmp(s_entries[i].key, key) == 0) {
            return &s_entries[i];
        }
    }
    if (create) {
        for (size_t i = 0; i < 256; ++i) {
            if (!s_entries[i].key) {
                s_entries[i].space = space;
                s_entries[i].key = strdup(key);
                assert(s_entries[i].key);
                return &s_entries[i];
            }
        }
    }
    return NULL;
}

void mock_nvs_set_active(bool active)
{
    pthread_mutex_lock(&s_mutex);
    s_nvs_active = active;
    pthread_mutex_unlock(&s_mutex);
}

void mock_nvs_reset(void)
{
    pthread_mutex_lock(&s_mutex);
    for (size_t i = 0; i < 256; ++i) {
        free(s_entries[i].key);
        free(s_entries[i].data);
    }
    memset(s_entries, 0, sizeof(s_entries));
    memset(s_spaces, 0, sizeof(s_spaces));
    s_failed_key[0] = '\0';
    s_fail_commit = false;
    s_writes = 0;
    pthread_mutex_unlock(&s_mutex);
}

void mock_nvs_fail_write(const char *key)
{
    pthread_mutex_lock(&s_mutex);
    snprintf(s_failed_key, sizeof(s_failed_key), "%s", key);
    pthread_mutex_unlock(&s_mutex);
}

void mock_nvs_fail_commit(void)
{
    pthread_mutex_lock(&s_mutex);
    s_fail_commit = true;
    pthread_mutex_unlock(&s_mutex);
}

unsigned mock_nvs_writes(void)
{
    pthread_mutex_lock(&s_mutex);
    unsigned value = s_writes;
    pthread_mutex_unlock(&s_mutex);
    return value;
}

esp_err_t __wrap_nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    if (!s_nvs_active) {
        return __real_nvs_open(name, mode, out);
    }
    (void)mode;
    pthread_mutex_lock(&s_mutex);
    for (unsigned i = 0; i < 8; ++i) {
        if (!s_spaces[i][0] || strcmp(s_spaces[i], name) == 0) {
            snprintf(s_spaces[i], sizeof(s_spaces[i]), "%s", name);
            *out = i + 1;
            pthread_mutex_unlock(&s_mutex);
            return ESP_OK;
        }
    }
    pthread_mutex_unlock(&s_mutex);
    return ESP_ERR_NO_MEM;
}

void __wrap_nvs_close(nvs_handle_t handle)
{
    if (!s_nvs_active) {
        __real_nvs_close(handle);
        return;
    }
    (void)handle;
}

static esp_err_t get_entry(nvs_handle_t handle, const char *key, void *out, size_t *size, bool blob)
{
    pthread_mutex_lock(&s_mutex);
    mock_nvs_entry_t *entry = find_entry(handle, key, false);
    esp_err_t err = !entry ? ESP_ERR_NVS_NOT_FOUND :
                    entry->blob != blob ? ESP_ERR_NVS_TYPE_MISMATCH : ESP_OK;
    if (err == ESP_OK) {
        if (out && *size < entry->size) {
            err = ESP_ERR_NVS_INVALID_LENGTH;
        } else if (out) {
            memcpy(out, entry->data, entry->size);
        }
        *size = entry->size;
    }
    pthread_mutex_unlock(&s_mutex);
    return err;
}

esp_err_t __wrap_nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *size)
{
    if (!s_nvs_active) {
        return __real_nvs_get_str(handle, key, out, size);
    }
    return get_entry(handle, key, out, size, false);
}

esp_err_t __wrap_nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *size)
{
    if (!s_nvs_active) {
        return __real_nvs_get_blob(handle, key, out, size);
    }
    return get_entry(handle, key, out, size, true);
}

static esp_err_t set_entry(nvs_handle_t handle, const char *key, const void *data, size_t size, bool blob)
{
    pthread_mutex_lock(&s_mutex);
    if (strcmp(s_failed_key, key) == 0) {
        s_failed_key[0] = '\0';
        pthread_mutex_unlock(&s_mutex);
        return ESP_FAIL;
    }
    mock_nvs_entry_t *entry = find_entry(handle, key, true);
    assert(entry);
    void *copy = malloc(size);
    assert(copy);
    memcpy(copy, data, size);
    free(entry->data);
    entry->data = copy;
    entry->size = size;
    entry->blob = blob;
    ++s_writes;
    pthread_mutex_unlock(&s_mutex);
    return ESP_OK;
}

esp_err_t __wrap_nvs_set_str(nvs_handle_t handle, const char *key, const char *text)
{
    if (!s_nvs_active) {
        return __real_nvs_set_str(handle, key, text);
    }
    return set_entry(handle, key, text, strlen(text) + 1, false);
}

esp_err_t __wrap_nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size)
{
    if (!s_nvs_active) {
        return __real_nvs_set_blob(handle, key, data, size);
    }
    return set_entry(handle, key, data, size, true);
}

esp_err_t __wrap_nvs_erase_key(nvs_handle_t handle, const char *key)
{
    if (!s_nvs_active) {
        return __real_nvs_erase_key(handle, key);
    }
    pthread_mutex_lock(&s_mutex);
    mock_nvs_entry_t *entry = find_entry(handle, key, false);
    if (entry) {
        free(entry->key);
        free(entry->data);
        memset(entry, 0, sizeof(*entry));
        ++s_writes;
    }
    pthread_mutex_unlock(&s_mutex);
    return ESP_OK;
}

esp_err_t __wrap_nvs_commit(nvs_handle_t handle)
{
    if (!s_nvs_active) {
        return __real_nvs_commit(handle);
    }
    (void)handle;
    pthread_mutex_lock(&s_mutex);
    bool failed = s_fail_commit;
    s_fail_commit = false;
    pthread_mutex_unlock(&s_mutex);
    return failed ? ESP_FAIL : ESP_OK;
}
