/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief mDNS service type advertised and queried for MCP servers
 */
#define MCP_MDNS_SERVICE_TYPE "_mcp"

/**
 * @brief mDNS transport protocol for MCP services
 */
#define MCP_MDNS_SERVICE_PROTO "_tcp"

/**
 * @brief Default mDNS discovery timeout in milliseconds
 */
#define MCP_MDNS_DEFAULT_TIMEOUT_MS 3000

/**
 * @brief Default MCP HTTP endpoint path advertised in TXT records
 */
#define MCP_MDNS_DEFAULT_ENDPOINT "mcp"

/**
 * @brief Default mDNS hostname
 */
#define MCP_MDNS_DEFAULT_HOSTNAME "esp-claw"

/**
 * @brief Default mDNS instance name
 */
#define MCP_MDNS_DEFAULT_INSTANCE "ESP-Claw"

/**
 * @brief Default MCP server TCP port
 */
#define MCP_MDNS_DEFAULT_SERVER_PORT 18791

/**
 * @brief Default MCP control TCP port
 */
#define MCP_MDNS_DEFAULT_CTRL_PORT 18792

/**
 * @brief Host-owned mDNS lifecycle handle shared by MCP discovery and advertisement
 *
 *        Only one instance may own the underlying ESP-IDF mDNS SDK singleton at a time.
 */
typedef struct mcp_mdns_t *mcp_mdns_handle_t;

/**
 * @brief Configuration for an MCP mDNS instance
 */
typedef struct {
    const char *hostname;      /*!< mDNS hostname (1..63 bytes) */
    const char *instance_name; /*!< mDNS instance name (1..63 bytes) */
    const char *endpoint;      /*!< MCP endpoint path advertised in TXT record (1..127 bytes) */
    uint16_t server_port;      /*!< Non-zero MCP server TCP port */
    uint16_t ctrl_port;        /*!< Non-zero MCP control TCP port */
} mcp_mdns_config_t;

/**
 * @brief Default MCP mDNS configuration
 */
#define MCP_MDNS_DEFAULT_CONFIG() {                                                                    \
    .hostname = MCP_MDNS_DEFAULT_HOSTNAME, .instance_name = MCP_MDNS_DEFAULT_INSTANCE,                \
    .endpoint = MCP_MDNS_DEFAULT_ENDPOINT, .server_port = MCP_MDNS_DEFAULT_SERVER_PORT,                \
    .ctrl_port = MCP_MDNS_DEFAULT_CTRL_PORT,                                                           \
}

/**
 * @brief Create an MCP mDNS instance
 *
 *        Copies all configuration strings internally. Only one instance may own the SDK mDNS
 *        singleton at any time.
 *
 * @param[in]  config  mDNS configuration
 * @param[out] out     Created mDNS handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or out is NULL, invalid string lengths, or zero port
 *       - ESP_ERR_INVALID_STATE  Another instance already owns the SDK mDNS singleton
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t mcp_mdns_create(const mcp_mdns_config_t *config, mcp_mdns_handle_t *out);

/**
 * @brief Destroy an MCP mDNS instance and release SDK mDNS resources if started by this owner
 *
 * @note The host must quiesce all borrowers before calling this function.
 *
 * @param[in] handle  mDNS handle, NULL is ignored
 *
 * @return
 *       - ESP_OK  On success, or handle is NULL
 */
esp_err_t mcp_mdns_delete(mcp_mdns_handle_t handle);

/**
 * @brief Initialize the mDNS SDK with the configured hostname and instance name
 *
 *        Idempotent when already started.
 *
 * @param[in] handle  mDNS handle
 *
 * @return
 *       - ESP_OK               On success, or already started
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from mdns_init(), mdns_hostname_set(), or mdns_instance_name_set()
 */
esp_err_t mcp_mdns_start(mcp_mdns_handle_t handle);

/**
 * @brief Advertise the MCP service via mDNS
 *
 *        Starts the mDNS SDK if not yet running. Idempotent when already advertised.
 *
 * @param[in] handle  mDNS handle
 *
 * @return
 *       - ESP_OK               On success, or already advertised
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from mDNS initialization or mdns_service_add()
 */
esp_err_t mcp_mdns_add_service(mcp_mdns_handle_t handle);

/**
 * @brief Remove the MCP service advertisement and release SDK mDNS resources
 *
 *        A subsequent mcp_mdns_start(), mcp_mdns_add_service(), or mcp_mdns_query_devices()
 *        restarts mDNS.
 *
 * @param[in] handle  mDNS handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from mdns_service_remove()
 */
esp_err_t mcp_mdns_remove_service(mcp_mdns_handle_t handle);

/**
 * @brief Read the stored mDNS configuration
 *
 *        The returned string pointers are borrowed from handle and remain valid until
 *        mcp_mdns_delete().
 *
 * @param[in]  handle  mDNS handle
 * @param[out] out     Output configuration struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 */
esp_err_t mcp_mdns_get_config(mcp_mdns_handle_t handle, mcp_mdns_config_t *out);

/**
 * @brief Synchronously discover MCP devices over mDNS and return a JSON object
 *
 *        The returned JSON object contains `devices` (array) and `count` (number). Caller owns
 *        `*out` and must free it with cJSON_Delete().
 *
 * @param[in]  handle        mDNS handle
 * @param[in]  timeout_ms    Query timeout in milliseconds, in [1, 10000]
 * @param[in]  include_self  If true, include this device when advertised
 * @param[out] out           Allocated cJSON result object
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or out is NULL, or timeout_ms is outside [1, 10000]
 *       - ESP_ERR_INVALID_STATE  Another mDNS operation holds the instance lock
 *       - ESP_ERR_NO_MEM         Out of memory building the JSON response
 *       - Others                 Error from mDNS initialization or mdns_query_ptr()
 */
esp_err_t mcp_mdns_query_devices(mcp_mdns_handle_t handle, uint32_t timeout_ms, bool include_self, cJSON **out);

#ifdef __cplusplus
}
#endif
