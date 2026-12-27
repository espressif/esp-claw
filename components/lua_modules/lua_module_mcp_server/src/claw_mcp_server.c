/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Host-owned exports and listener. Execution remains in claw_lua_runtime.
#include "mcp_server_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_paths.h"
#include "esp_log.h"

static const char *TAG = "mcp_server";

static bool server_name_valid(const char *name)
{
    if (!name || !name[0] || strlen(name) >= CLAW_MCP_MAX_NAME) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (!isalnum(*p) && *p != '_' && *p != '-' && *p != '.') {
            return false;
        }
    }
    return true;
}

static bool server_path_valid(const char *path)
{
    if (!path || strlen(path) >= CLAW_LUA_JOB_PATH_SIZE || strchr(path, '\\')) {
        return false;
    }
    bool rooted = false;
    for (unsigned i = 0; i < CLAW_PATH_ROOT_MAX; ++i) {
        const char *root = claw_paths_get(i);
        if (root && !strncmp(path, root, strlen(root)) && path[strlen(root)] == '/') {
            rooted = true;
        }
    }
    if (!rooted) {
        return false;
    }
    const char *part = path + 1;
    while (*part) {
        const char *end = strchr(part, '/');
        size_t size = end ? (size_t)(end - part) : strlen(part);
        if (!size || part[size - 1] == '.' || part[size - 1] == ' ' || memchr(part, '~', size)) {
            return false;
        }
        part += size;
        if (*part) {
            ++part;
        }
    }
    return true;
}

static void server_script_free(mcp_script_t *script)
{
    free((void *)script->config.name);
    free((void *)script->config.description);
    free((void *)script->config.path);
    for (size_t i = 0; i < script->config.property_count; ++i) {
        free((void *)script->config.properties[i]);
    }
    memset(script, 0, sizeof(*script));
}

esp_err_t claw_mcp_server_create(const claw_mcp_server_config_t *config, claw_mcp_server_handle_t *out)
{
    if (!config || !out || !config->runtime || !config->discovery) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_mcp_server_handle_t server = calloc(1, sizeof(*server));
    if (!server) {
        return ESP_ERR_NO_MEM;
    }
    server->config = *config;
#if !CONFIG_LUA_MODULE_MCP_SERVER_DEVELOPMENT
    if (server->config.development_enabled) {
        ESP_LOGW(TAG, "Development tools disabled at build time");
        server->config.development_enabled = false;
    }
#endif
    atomic_init(&server->stopping, false);
    server->control = xSemaphoreCreateMutex();
    esp_err_t err = server->control ? mcp_mdns_get_config(config->discovery, &server->identity) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        const char *endpoint = server->identity.endpoint;
        if (*endpoint == '/') {
            ++endpoint;
        }
        if (!server_name_valid(endpoint)) {
            err = ESP_ERR_INVALID_ARG;
        } else {
            server->endpoint = strdup(endpoint);
            if (asprintf(&server->uri, "/%s", endpoint) < 0) {
                server->uri = NULL;
            }
        }
        if (err == ESP_OK && (!server->endpoint || !server->uri)) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err != ESP_OK) {
        claw_mcp_server_delete(server);
        return err;
    }
    *out = server;
    return ESP_OK;
}

esp_err_t claw_mcp_server_register_script(claw_mcp_server_handle_t server, const claw_mcp_script_config_t *config)
{
    if (!server || !config || claw_mcp_development_tool(config->name) || !server_name_valid(config->name) || !config->description ||
            strlen(config->description) >= CLAW_MCP_MAX_DESCRIPTION || !server_path_valid(config->path) ||
            config->property_count > CLAW_MCP_MAX_PROPERTIES || !config->timeout_ms ||
            config->timeout_ms > CLAW_MCP_MAX_TIMEOUT_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < config->property_count; ++i) {
        if (!server_name_valid(config->properties[i])) {
            return ESP_ERR_INVALID_ARG;
        }
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(config->properties[i], config->properties[j])) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    if (xSemaphoreTake(server->control, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    if (server->running) {
        err = ESP_ERR_INVALID_STATE;
    } else if (server->script_count == CLAW_MCP_MAX_TOOLS) {
        err = ESP_ERR_INVALID_SIZE;
    }
    for (size_t i = 0; err == ESP_OK && i < server->script_count; ++i) {
        if (!strcmp(server->scripts[i].config.name, config->name)) {
            err = ESP_ERR_INVALID_STATE;
        }
    }
    if (err != ESP_OK) {
        xSemaphoreGive(server->control);
        return err;
    }
    mcp_script_t *script = &server->scripts[server->script_count];
    script->config.name = strdup(config->name);
    script->config.description = strdup(config->description);
    script->config.path = strdup(config->path);
    script->config.timeout_ms = config->timeout_ms;
    script->config.property_count = config->property_count;
    if (!script->config.name || !script->config.description || !script->config.path) {
        err = ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < config->property_count; ++i) {
        script->config.properties[i] = strdup(config->properties[i]);
        if (!script->config.properties[i]) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        ++server->script_count;
    } else {
        server_script_free(script);
    }
    xSemaphoreGive(server->control);
    return err;
}

esp_err_t claw_mcp_server_start(claw_mcp_server_handle_t server)
{
    if (!server) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(server->control, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (server->running) {
        xSemaphoreGive(server->control);
        return ESP_OK;
    }
    if (server->http) {
        xSemaphoreGive(server->control);
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&server->stopping, false);
    esp_err_t err = claw_mcp_http_start(server);
    if (err == ESP_OK) {
        err = mcp_mdns_add_service(server->config.discovery);
    }
    if (err != ESP_OK && server->http) {
        atomic_store(&server->stopping, true);
        esp_err_t stopped = httpd_stop(server->http);
        if (stopped == ESP_OK) {
            server->http = NULL;
        } else {
            err = stopped;
        }
    }
    server->running = err == ESP_OK;
    xSemaphoreGive(server->control);
    return err;
}

esp_err_t claw_mcp_server_stop(claw_mcp_server_handle_t server)
{
    if (!server) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(server->control, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&server->stopping, true);
    esp_err_t err = ESP_OK;
    if (server->http) {
        err = httpd_stop(server->http);
        if (err == ESP_OK) {
            server->http = NULL;
        }
    }
    if (!server->http) {
        server->running = false;
        for (unsigned i = 0; i < MCP_SERVER_MAX_SESSIONS; ++i) {
            claw_mcp_clear_session(server, &server->sessions[i]);
        }
        esp_err_t mdns_err = mcp_mdns_remove_service(server->config.discovery);
        if (err == ESP_OK) {
            err = mdns_err;
        }
    }
    xSemaphoreGive(server->control);
    return err;
}

void claw_mcp_clear_session(claw_mcp_server_handle_t server, mcp_session_t *session)
{
    if (session->token[0]) {
        const claw_execution_context_t context = {
            .source = CLAW_EXECUTION_MCP, .principal = "mcp-server", .session_id = session->id
        };
        (void)claw_lua_runtime_cancel_all(server->config.runtime, NULL, &context);
    }
    memset(session, 0, sizeof(*session));
}

esp_err_t claw_mcp_server_delete(claw_mcp_server_handle_t server)
{
    if (!server) {
        return ESP_OK;
    }
    if (server->running || server->http) {
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < server->script_count; ++i) {
        server_script_free(&server->scripts[i]);
    }
    if (server->control) {
        vSemaphoreDelete(server->control);
    }
    free(server->endpoint);
    free(server->uri);
    free(server);
    return ESP_OK;
}

bool claw_mcp_server_is_running(claw_mcp_server_handle_t handle)
{
    if (!handle) {
        return false;
    }
    xSemaphoreTake(handle->control, portMAX_DELAY);
    bool running = handle->running;
    xSemaphoreGive(handle->control);
    return running;
}
