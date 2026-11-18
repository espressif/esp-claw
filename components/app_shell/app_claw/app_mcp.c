// SPDX-License-Identifier: Apache-2.0
#include "app_mcp.h"
#include <stdlib.h>
typedef struct {
    claw_lua_runtime_handle_t runtime;
    claw_app_service_handle_t apps;
    bool ready;
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
    mcp_mdns_handle_t discovery;
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
    claw_mcp_server_handle_t server;
    claw_service_ref_handle_t reference;
    bool resume;
#endif
} app_mcp_t;
static app_mcp_t *s_mcp;
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
mcp_mdns_handle_t app_mcp_discovery_get(void) { return s_mcp ? s_mcp->discovery : NULL; }
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
claw_service_ref_handle_t app_mcp_server_ref_get(void) { return s_mcp ? s_mcp->reference : NULL; }
#endif
esp_err_t app_mcp_create(claw_lua_runtime_handle_t runtime, claw_app_service_handle_t apps, bool enabled)
{
    if (s_mcp) return ESP_ERR_INVALID_STATE;
    s_mcp = calloc(1, sizeof(*s_mcp));
    if (!s_mcp) return ESP_ERR_NO_MEM;
    s_mcp->runtime = runtime;
    s_mcp->apps = apps;
    esp_err_t err = ESP_OK;
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
    const mcp_mdns_config_t config = {.hostname = MCP_MDNS_DEFAULT_HOSTNAME, .instance_name = MCP_MDNS_DEFAULT_INSTANCE,
        .endpoint = MCP_MDNS_DEFAULT_ENDPOINT, .server_port = MCP_MDNS_DEFAULT_SERVER_PORT, .ctrl_port = MCP_MDNS_DEFAULT_CTRL_PORT};
    err = mcp_mdns_create(&config, &s_mcp->discovery);
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
    if (err == ESP_OK) err = claw_service_ref_create(&s_mcp->reference);
    if (err == ESP_OK) err = app_mcp_configure(enabled);
#else
    (void)enabled;
#endif
    if (err != ESP_OK) { (void)app_mcp_stop(); (void)app_mcp_delete(); }
    return err;
}
esp_err_t app_mcp_configure(bool enabled)
{
#if CONFIG_APP_CLAW_MCP_SERVER
    if (!s_mcp || !s_mcp->reference) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!enabled) {
        if (s_mcp->server && claw_mcp_server_is_running(s_mcp->server)) s_mcp->resume = true;
        err = claw_service_ref_quiesce(s_mcp->reference, 5000);
        if (err == ESP_OK && s_mcp->server) err = claw_mcp_server_stop(s_mcp->server);
        if (err == ESP_OK) err = claw_service_ref_set(s_mcp->reference, NULL);
        return err;
    }
    if (!s_mcp->server) {
        const claw_mcp_server_config_t config = {.runtime = s_mcp->runtime, .discovery = s_mcp->discovery, .apps = s_mcp->apps,
#ifdef CONFIG_APP_CLAW_MCP_DEVELOPMENT
            .development_enabled = true,
#endif
#ifdef CONFIG_APP_CLAW_MCP_STACK_PSRAM
            .http_stack_in_psram = true,
#endif
        };
        err = claw_mcp_server_create(&config, &s_mcp->server);
    }
    bool autostart = false;
#ifdef CONFIG_APP_CLAW_MCP_DEVELOPMENT
    autostart = s_mcp->ready;
#endif
    if (err == ESP_OK && (s_mcp->resume || autostart)) err = claw_mcp_server_start(s_mcp->server);
    if (err == ESP_OK) s_mcp->resume = false;
    return err == ESP_OK ? claw_service_ref_set(s_mcp->reference, s_mcp->server) : err;
#else
    (void)enabled; return ESP_ERR_NOT_SUPPORTED;
#endif
}
esp_err_t app_mcp_start(void)
{
    if (!s_mcp) return ESP_ERR_INVALID_STATE;
    s_mcp->ready = true;
#if CONFIG_APP_CLAW_MCP_SERVER && CONFIG_APP_CLAW_MCP_DEVELOPMENT
    if (s_mcp->server) return claw_mcp_server_start(s_mcp->server);
#endif
    return ESP_OK;
}

esp_err_t app_mcp_stop(void)
{
#if CONFIG_APP_CLAW_MCP_SERVER
    return s_mcp && s_mcp->reference ? app_mcp_configure(false) : ESP_OK;
#else
    return ESP_OK;
#endif
}
esp_err_t app_mcp_delete(void)
{
    if (!s_mcp) return ESP_OK;
#if CONFIG_APP_CLAW_MCP_SERVER
    esp_err_t err = s_mcp->server ? claw_mcp_server_delete(s_mcp->server) : ESP_OK;
    if (err != ESP_OK) return err;
    s_mcp->server = NULL;
    if (s_mcp->reference) {
        err = claw_service_ref_delete(s_mcp->reference);
        if (err != ESP_OK) return err;
        s_mcp->reference = NULL;
    }
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
    if (s_mcp->discovery) {
        esp_err_t error = mcp_mdns_delete(s_mcp->discovery);
        if (error != ESP_OK) return error;
    }
#endif
    free(s_mcp); s_mcp = NULL;
    return ESP_OK;
}
