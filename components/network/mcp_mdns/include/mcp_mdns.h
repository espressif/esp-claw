/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// One host-owned mDNS lifecycle shared by MCP discovery and advertisement.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
#define MCP_MDNS_SERVICE_TYPE "_mcp"
#define MCP_MDNS_SERVICE_PROTO "_tcp"
#define MCP_MDNS_DEFAULT_TIMEOUT_MS 3000
#define MCP_MDNS_DEFAULT_ENDPOINT "mcp"
#define MCP_MDNS_DEFAULT_HOSTNAME "esp-claw"
#define MCP_MDNS_DEFAULT_INSTANCE "ESP-Claw"
#define MCP_MDNS_DEFAULT_SERVER_PORT 18791
#define MCP_MDNS_DEFAULT_CTRL_PORT 18792

typedef struct mcp_mdns_t *mcp_mdns_handle_t;
typedef struct {
    const char *hostname;
    const char *instance_name;
    const char *endpoint;
    uint16_t server_port;
    uint16_t ctrl_port;
} mcp_mdns_config_t;
#define MCP_MDNS_DEFAULT_CONFIG() {                                                                    \
    .hostname = MCP_MDNS_DEFAULT_HOSTNAME, .instance_name = MCP_MDNS_DEFAULT_INSTANCE,                \
    .endpoint = MCP_MDNS_DEFAULT_ENDPOINT, .server_port = MCP_MDNS_DEFAULT_SERVER_PORT,                \
    .ctrl_port = MCP_MDNS_DEFAULT_CTRL_PORT,                                                           \
}

// create copies all strings; only one object may own the SDK mDNS singleton.
esp_err_t mcp_mdns_create(const mcp_mdns_config_t *config, mcp_mdns_handle_t *out);
// Host quiesces borrowers before delete. SDK teardown only affects this owner.
esp_err_t mcp_mdns_delete(mcp_mdns_handle_t handle);
esp_err_t mcp_mdns_start(mcp_mdns_handle_t handle);
esp_err_t mcp_mdns_add_service(mcp_mdns_handle_t handle);
// Removes advertisement and releases SDK resources; later start/query restarts it.
esp_err_t mcp_mdns_remove_service(mcp_mdns_handle_t handle);
// Immutable strings are borrowed until delete. Advertisement state is copied.
esp_err_t mcp_mdns_get_config(mcp_mdns_handle_t handle, mcp_mdns_config_t *out);
// Synchronous query, 1..10000 ms. Caller owns *out with cJSON_Delete.
esp_err_t mcp_mdns_query_devices(mcp_mdns_handle_t handle, uint32_t timeout_ms, bool include_self, cJSON **out);
