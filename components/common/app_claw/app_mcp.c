// Application-owned MCP handles; no generic capability dispatch layer.
#include "app_mcp.h"
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
static mcp_mdns_handle_t s_discovery;
mcp_mdns_handle_t app_mcp_discovery_get(void)
{
    return s_discovery;
}
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
static claw_mcp_server_handle_t s_server;
claw_mcp_server_handle_t app_mcp_server_get(void)
{
    return s_server;
}
#endif
esp_err_t app_mcp_create(claw_lua_runtime_handle_t runtime, bool server_enabled)
{
    (void)runtime;
    (void)server_enabled;
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
    if (s_discovery)
        return ESP_ERR_INVALID_STATE;
    mcp_mdns_config_t config = {.hostname = MCP_MDNS_DEFAULT_HOSTNAME,
                                .instance_name = MCP_MDNS_DEFAULT_INSTANCE,
                                .endpoint = MCP_MDNS_DEFAULT_ENDPOINT,
                                .server_port = MCP_MDNS_DEFAULT_SERVER_PORT,
                                .ctrl_port = MCP_MDNS_DEFAULT_CTRL_PORT};
    esp_err_t err = mcp_mdns_create(&config, &s_discovery);
    if (err != ESP_OK)
        return err;
#if CONFIG_APP_CLAW_MCP_SERVER
    const claw_mcp_server_config_t server = {.runtime = runtime, .discovery = s_discovery};
    if (server_enabled)
        err = claw_mcp_server_create(&server, &s_server);
    if (err != ESP_OK) {
        mcp_mdns_delete(s_discovery);
        s_discovery = NULL;
        return err;
    }
#endif
#endif
    return ESP_OK;
}
esp_err_t app_mcp_stop(void)
{
#if CONFIG_APP_CLAW_MCP_SERVER
    if (s_server)
        return claw_mcp_server_stop(s_server);
#endif
    return ESP_OK;
}
esp_err_t app_mcp_delete(void)
{
#if CONFIG_APP_CLAW_MCP_SERVER
    esp_err_t err = s_server ? claw_mcp_server_delete(s_server) : ESP_OK;
    if (err != ESP_OK)
        return err;
    s_server = NULL;
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP || CONFIG_APP_CLAW_MCP_SERVER
    esp_err_t discovery_err = s_discovery ? mcp_mdns_delete(s_discovery) : ESP_OK;
    if (discovery_err != ESP_OK)
        return discovery_err;
    s_discovery = NULL;
#endif
    return ESP_OK;
}
