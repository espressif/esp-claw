/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "settings_store.h"
#include <stdlib.h>
#include <string.h>
#include "nvs.h"
#define SETTINGS_RECORD_MAX_BYTES 4096
struct settings_store_t {
    nvs_handle_t nvs;
};
esp_err_t settings_store_create(const settings_store_config_t *config, settings_store_handle_t *out)
{
    if (!config || !config->namespace_name || !config->namespace_name[0] ||
            strlen(config->namespace_name) > 15 || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    settings_store_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = nvs_open(config->namespace_name, NVS_READWRITE, &handle->nvs);
    if (err != ESP_OK) {
        free(handle);
        return err;
    }
    *out = handle;
    return ESP_OK;
}

esp_err_t settings_store_delete(settings_store_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_close(handle->nvs);
    free(handle);
    return ESP_OK;
}

esp_err_t settings_store_get_string(settings_store_handle_t handle, const char *key, char *buf,
                                    size_t size, const char *fallback)
{
    if (!handle || !key || !buf || !size) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t required = size;
    esp_err_t err = nvs_get_str(handle->nvs, key, buf, &required);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        if (strlcpy(buf, fallback ? fallback : "", size) >= size) {
            return ESP_ERR_INVALID_SIZE;
        }
        return ESP_OK;
    }
    return err;
}

esp_err_t settings_store_has_key(settings_store_handle_t handle, const char *key, bool *exists)
{
    if (!handle || !key || !exists) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t size = 0;
    esp_err_t err = nvs_get_str(handle->nvs, key, NULL, &size);
    *exists = err == ESP_OK || err == ESP_ERR_NVS_TYPE_MISMATCH;
    return err == ESP_ERR_NVS_NOT_FOUND || err == ESP_ERR_NVS_TYPE_MISMATCH ? ESP_OK : err;
}

esp_err_t settings_store_set_string(settings_store_handle_t handle, const char *key, const char *value)
{
    if (!handle || !key || !value) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = nvs_set_str(handle->nvs, key, value);
    return err == ESP_OK ? nvs_commit(handle->nvs) : err;
}

esp_err_t settings_store_read_record(settings_store_handle_t handle, const char *key, char **out)
{
    if (!handle || !key || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    size_t size = 0;
    esp_err_t err = nvs_get_blob(handle->nvs, key, NULL, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        return err;
    }
    if (!size || size > SETTINGS_RECORD_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    char *record = malloc(size + 1);
    if (!record) {
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_blob(handle->nvs, key, record, &size);
    if (err != ESP_OK) {
        free(record);
        return err;
    }
    if (memchr(record, 0, size)) {
        free(record);
        return ESP_ERR_INVALID_RESPONSE;
    }
    record[size] = '\0';
    *out = record;
    return ESP_OK;
}

esp_err_t settings_store_write_record(settings_store_handle_t handle, const char *key, const char *record)
{
    if (!handle || !key || !record) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t size = strlen(record);
    if (!size || size > SETTINGS_RECORD_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = nvs_set_blob(handle->nvs, key, record, size);
    return err == ESP_OK ? nvs_commit(handle->nvs) : err;
}

esp_err_t settings_store_erase_record(settings_store_handle_t handle, const char *key)
{
    if (!handle || !key) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = nvs_erase_key(handle->nvs, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    return err == ESP_OK ? nvs_commit(handle->nvs) : err;
}
