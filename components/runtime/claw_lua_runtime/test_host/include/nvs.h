/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#include <stddef.h>
typedef unsigned nvs_handle_t;
#define NVS_READONLY 0
#define NVS_READWRITE 1
#define ESP_ERR_NVS_NOT_FOUND 0x1102
static inline esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    (void)name;
    (void)mode;
    (void)out;
    return ESP_ERR_NVS_NOT_FOUND;
}

static inline void nvs_close(nvs_handle_t handle)
{
    (void)handle;
}

static inline esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *size)
{
    (void)handle;
    (void)key;
    (void)out;
    (void)size;
    return ESP_ERR_NVS_NOT_FOUND;
}

static inline esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    (void)handle;
    (void)key;
    (void)value;
    return ESP_ERR_NVS_NOT_FOUND;
}

static inline esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;
    return ESP_OK;
}
