/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
typedef struct settings_store_t *settings_store_handle_t;
typedef struct {
    const char *namespace_name;
} settings_store_config_t;
// Each object owns one NVS namespace; records are single NVS values.
esp_err_t settings_store_create(const settings_store_config_t *config, settings_store_handle_t *out);
esp_err_t settings_store_delete(settings_store_handle_t handle);
esp_err_t settings_store_get_string(settings_store_handle_t handle, const char *key, char *buf, size_t size, const char *fallback);
esp_err_t settings_store_has_key(settings_store_handle_t handle, const char *key, bool *exists);
esp_err_t settings_store_set_string(settings_store_handle_t handle, const char *key, const char *value);
// Allocated result belongs to caller; absent records return ESP_ERR_NOT_FOUND.
esp_err_t settings_store_read_record(settings_store_handle_t handle, const char *key, char **out);
esp_err_t settings_store_write_record(settings_store_handle_t handle, const char *key, const char *record);

esp_err_t settings_store_erase_record(settings_store_handle_t handle, const char *key);
