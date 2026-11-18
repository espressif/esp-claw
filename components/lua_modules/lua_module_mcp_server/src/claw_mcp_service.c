/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_mcp_service.h"

#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"

#define MCP_SERVICE_DRAIN_MS 5000

static const char *TAG = "mcp_service";

struct claw_mcp_service_t {
    claw_service_ref_handle_t ref;
    claw_mcp_server_handle_t server;
    claw_mcp_service_config_t config;
    bool resume;
    bool ready;
    bool enabled;
};

esp_err_t claw_mcp_service_create(const claw_mcp_service_config_t *config, claw_mcp_service_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && config->runtime && ret_handle, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    *ret_handle = NULL;
    claw_mcp_service_handle_t handle = calloc(1, sizeof(*handle));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory for MCP service");
    handle->config = *config;
    esp_err_t err = claw_service_ref_create(&handle->ref);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "create reference failed: %s", esp_err_to_name(err));
        free(handle);
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}

static esp_err_t mcp_service_disable(claw_mcp_service_handle_t handle, uint32_t timeout_ms)
{
    if (handle->server && claw_mcp_server_is_running(handle->server)) {
        handle->resume = true;
    }
    ESP_RETURN_ON_ERROR(claw_service_ref_quiesce(handle->ref, timeout_ms), TAG, "Drain MCP borrowers");
    if (handle->server) {
        ESP_RETURN_ON_ERROR(claw_mcp_server_stop(handle->server), TAG, "Stop MCP server");
    }
    handle->enabled = false;
    return claw_service_ref_set(handle->ref, NULL);
}

static esp_err_t mcp_service_enable(claw_mcp_service_handle_t handle)
{
    if (!handle->server) {
        ESP_RETURN_ON_ERROR(claw_mcp_server_create(&handle->config, &handle->server), TAG, "Create MCP server");
    }
    // Development hosts own the listener; others leave starting it to scripts.
    const bool autostart = handle->config.development_enabled && handle->ready;
    if ((handle->resume || autostart) && !claw_mcp_server_is_running(handle->server)) {
        ESP_RETURN_ON_ERROR(claw_mcp_server_start(handle->server), TAG, "Start MCP server");
    }
    handle->resume = false;
    handle->enabled = true;
    return claw_service_ref_set(handle->ref, handle->server);
}

esp_err_t claw_mcp_service_start(claw_mcp_service_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    handle->ready = true;
    if (handle->config.development_enabled && handle->enabled && !claw_mcp_server_is_running(handle->server)) {
        ESP_RETURN_ON_ERROR(claw_mcp_server_start(handle->server), TAG, "Start MCP development listener");
    }
    return ESP_OK;
}

esp_err_t claw_mcp_service_apply_settings(claw_mcp_service_handle_t handle, const mcp_server_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    return strcmp(settings->mcp_server_enabled, "true") == 0 ? mcp_service_enable(handle)
                                                             : mcp_service_disable(handle, MCP_SERVICE_DRAIN_MS);
}

claw_service_ref_handle_t claw_mcp_service_get_ref(claw_mcp_service_handle_t handle)
{
    return handle ? handle->ref : NULL;
}

esp_err_t claw_mcp_service_stop(claw_mcp_service_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    return mcp_service_disable(handle, timeout_ms);
}

esp_err_t claw_mcp_service_delete(claw_mcp_service_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    if (handle->server) {
        ESP_RETURN_ON_ERROR(claw_mcp_server_delete(handle->server), TAG, "Delete MCP server");
        handle->server = NULL;
    }
    ESP_RETURN_ON_ERROR(claw_service_ref_delete(handle->ref), TAG, "Delete MCP reference");
    free(handle);
    return ESP_OK;
}
