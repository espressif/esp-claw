/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "nvs.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#define SLOT_COUNT 64
static struct {
    char key[16];
    void *data;
    size_t size;
} stored[SLOT_COUNT], pending[SLOT_COUNT];
static bool opened[SLOT_COUNT];
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
atomic_bool host_nvs_fail_commit;
static void lock(void)
{
    assert(!pthread_mutex_lock(&mutex));
}

static void unlock(void)
{
    assert(!pthread_mutex_unlock(&mutex));
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    (void)mode; assert(!strcmp(name, "scheduler")); lock();
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        if (!opened[i]) {
            opened[i] = true;
            *out = i;
            unlock();
            return ESP_OK;
        }
    }
    unlock(); return ESP_ERR_NO_MEM;
}

void nvs_close(nvs_handle_t h)
{
    lock();
    assert(opened[h]);
    opened[h] = false;
    free(pending[h].data);
    memset(&pending[h], 0, sizeof(pending[h]));
    unlock();
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *size)
{
    lock(); assert(opened[h]); esp_err_t err = ESP_ERR_NVS_NOT_FOUND;
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        if (!strcmp(stored[i].key, key)) {
            if (out && *size < stored[i].size) {
                err = ESP_ERR_INVALID_SIZE;
            } else {
                if (out) {
                    memcpy(out, stored[i].data, stored[i].size);
                }*size = stored[i].size;
                err = ESP_OK;
            } break;
        }
    }
    unlock(); return err;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t size)
{
    lock(); assert(opened[h]); void *copy = malloc(size); if (!copy) {
        unlock();
        return ESP_ERR_NO_MEM;
    }
    memcpy(copy, value, size); free(pending[h].data); pending[h].data = copy; pending[h].size = size; assert(strlen(key) < 16); strcpy(pending[h].key, key); unlock(); return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    lock(); assert(opened[h]); esp_err_t err = ESP_ERR_NVS_NOT_FOUND;
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        if (stored[i].key[0] && !strcmp(stored[i].key, key)) {
            free(stored[i].data);
            memset(&stored[i], 0, sizeof(stored[i]));
            err = ESP_OK;
            break;
        }
    }
    unlock(); return err;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    lock(); assert(opened[h]); if (atomic_load(&host_nvs_fail_commit)) {
        unlock();
        return ESP_FAIL;
    }
    unsigned target = SLOT_COUNT;
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        if (!strcmp(stored[i].key, pending[h].key)) {
            target = i;
            break;
        }
    }
    if (target == SLOT_COUNT) {
        for (unsigned i = 0; i < SLOT_COUNT; ++i) {
            if (!stored[i].key[0]) {
                target = i;
                break;
            }
        }
    }
    assert(target < SLOT_COUNT); free(stored[target].data); stored[target] = pending[h]; memset(&pending[h], 0, sizeof(pending[h])); unlock(); return ESP_OK;
}

void host_nvs_corrupt(void)
{
    lock();
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        if (stored[i].key[0]) {
            memset(stored[i].data, 0xff, stored[i].size);
        }
    } unlock();
}

void host_nvs_clear(void)
{
    lock();
    for (unsigned i = 0; i < SLOT_COUNT; ++i) {
        assert(!opened[i]);
        free(stored[i].data);
        memset(&stored[i], 0, sizeof(stored[i]));
    } unlock();
}
