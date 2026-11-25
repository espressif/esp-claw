/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lua_module_registry.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"

#define REGISTRY_INITIAL_CAPACITY 16

static const char *TAG = "claw_lua_modules";

typedef struct {
    const claw_lua_module_desc_t *desc;
    void *ctx;
} registry_entry_t;

struct claw_lua_module_registry_t {
    registry_entry_t *entries;
    size_t count;
    size_t capacity;
    bool installed;
};

static bool contains(claw_lua_module_registry_handle_t handle, const char *id)
{
    for (size_t i = 0; i < handle->count; ++i) {
        if (strcmp(handle->entries[i].desc->id, id) == 0) {
            return true;
        }
    }
    return false;
}

esp_err_t claw_lua_module_registry_create(claw_lua_module_registry_handle_t *ret_handle)
{
    if (!ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = calloc(1, sizeof(**ret_handle));
    return *ret_handle ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_lua_module_registry_delete(claw_lua_module_registry_handle_t handle)
{
    if (handle) {
        free(handle->entries);
        free(handle);
    }
    return ESP_OK;
}

esp_err_t claw_lua_module_registry_add(claw_lua_module_registry_handle_t handle, const claw_lua_module_desc_t *desc,
                                       void *ctx)
{
    if (!handle || !desc || !desc->id || !desc->id[0] || !desc->install) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->installed) {
        return ESP_ERR_INVALID_STATE;
    }
    if (contains(handle, desc->id)) {
        ESP_LOGW(TAG, "Lua module already added: %s", desc->id);
        return ESP_ERR_INVALID_STATE;
    }
    if (handle->count == handle->capacity) {
        size_t capacity = handle->capacity ? handle->capacity * 2 : REGISTRY_INITIAL_CAPACITY;
        registry_entry_t *entries = realloc(handle->entries, capacity * sizeof(*entries));
        if (!entries) {
            return ESP_ERR_NO_MEM;
        }
        handle->entries = entries;
        handle->capacity = capacity;
    }
    handle->entries[handle->count++] = (registry_entry_t) {
        .desc = desc, .ctx = ctx
    };
    return ESP_OK;
}

esp_err_t claw_lua_module_registry_install(claw_lua_module_registry_handle_t handle,
                                           claw_lua_runtime_handle_t runtime)
{
    if (!handle || !runtime) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->installed) {
        return ESP_ERR_INVALID_STATE;
    }
    handle->installed = true;
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < handle->count && err == ESP_OK; ++i) {
        err = handle->entries[i].desc->install(runtime, handle->entries[i].ctx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register Lua module %s: %s", handle->entries[i].desc->id, esp_err_to_name(err));
        }
    }
    // Installed modules own their bindings; the registry keeps only descriptors.
    for (size_t i = 0; i < handle->count; ++i) {
        handle->entries[i].ctx = NULL;
    }
    return err;
}
