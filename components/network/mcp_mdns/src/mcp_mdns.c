/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Owned mDNS initialization, bounded discovery and checked JSON serialization.
#include "mcp_mdns.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/ip_addr.h"
#include "mdns.h"
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#define MCP_MDNS_STATIC_ATTR EXT_RAM_BSS_ATTR
#else
#define MCP_MDNS_STATIC_ATTR
#endif

// Reservation only; all resources and state belong to the object.
static MCP_MDNS_STATIC_ATTR atomic_flag sdk_reserved = ATOMIC_FLAG_INIT;
struct mcp_mdns_t {
    mcp_mdns_config_t config;
    SemaphoreHandle_t mutex;
    bool started, advertised;
};
typedef struct {
    const char *hostname, *instance_name, *endpoint;
    uint16_t port;
} mcp_mdns_service_info_t;
typedef struct {
    const char *default_hostname, *default_endpoint;
    const mcp_mdns_service_info_t *self;
} mcp_mdns_query_config_t;

static const char *mcp_mdns_find_txt_value(const mdns_result_t *result, const char *key)
{
    if (!result || !key) {
        return NULL;
    }

    for (size_t i = 0; i < result->txt_count; i++) {
        if (result->txt[i].key && strcmp(result->txt[i].key, key) == 0) {
            return result->txt[i].value;
        }
    }

    return NULL;
}

static const char *mcp_mdns_pick_ip_string(const mdns_result_t *result, char *buf, size_t buf_size)
{
    if (!buf || buf_size == 0) {
        return NULL;
    }
    buf[0] = '\0';

    if (!result || !result->addr) {
        return NULL;
    }

    for (const mdns_ip_addr_t *addr = result->addr; addr; addr = addr->next) {
        if (ipaddr_ntoa_r((const ip_addr_t *)&addr->addr, buf, buf_size)) {
            return buf;
        }
    }

    return NULL;
}

static const char *mcp_mdns_get_self_ip_string(char *buf, size_t buf_size)
{
    esp_netif_t *netif = NULL;
    esp_netif_ip_info_t ip_info = {0};

    if (!buf || buf_size == 0) {
        return NULL;
    }
    buf[0] = '\0';

    netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!netif) {
        return NULL;
    }
    if (esp_netif_get_ip_info(netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
        return NULL;
    }

    snprintf(buf, buf_size, IPSTR, IP2STR(&ip_info.ip));
    return buf;
}

static esp_err_t mcp_mdns_append_device(cJSON *devices, const char *instance, const char *hostname, const char *ip,
                                        const char *url_host, uint16_t port, const char *endpoint)
{
    cJSON *device = NULL;
    char *server_url = NULL, *url = NULL;
    if (!devices || !hostname || !hostname[0] || strlen(hostname) > 63 || !endpoint || !endpoint[0] ||
            strlen(endpoint) > 127 || (instance && strlen(instance) > 63) || port == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *host = (url_host && url_host[0]) ? url_host : ((ip && ip[0]) ? ip : hostname);
    bool ipv6 = strchr(host, ':') != NULL;
    if (asprintf(&server_url, "http://%s%s%s:%u", ipv6 ? "[" : "", host, ipv6 ? "]" : "", (unsigned)port) < 0 ||
            asprintf(&url, "%s/%s", server_url, endpoint) < 0) {
        free(server_url);
        free(url);
        return ESP_ERR_NO_MEM;
    }
    device = cJSON_CreateObject();
    bool ok = device && cJSON_AddStringToObject(device, "instance", instance ? instance : "(unknown)") &&
              cJSON_AddStringToObject(device, "hostname", hostname) &&
              cJSON_AddStringToObject(device, "ip", ip ? ip : "(unresolved)") &&
              cJSON_AddNumberToObject(device, "port", port) && cJSON_AddStringToObject(device, "endpoint", endpoint) &&
              cJSON_AddStringToObject(device, "server_url", server_url) &&
              cJSON_AddStringToObject(device, "url", url) && cJSON_AddItemToArray(devices, device);
    free(server_url);
    free(url);
    if (!ok) {
        cJSON_Delete(device);
    }
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

static bool mcp_mdns_devices_has_match(const cJSON *devices, const char *hostname, uint16_t port, const char *endpoint)
{
    const cJSON *device = NULL;

    if (!cJSON_IsArray((cJSON *)devices) || !hostname || !hostname[0] || !endpoint || !endpoint[0]) {
        return false;
    }

    cJSON_ArrayForEach(device, (cJSON *)devices) {
        const cJSON *hostname_item = cJSON_GetObjectItemCaseSensitive((cJSON *)device, "hostname");
        const cJSON *port_item = cJSON_GetObjectItemCaseSensitive((cJSON *)device, "port");
        const cJSON *endpoint_item = cJSON_GetObjectItemCaseSensitive((cJSON *)device, "endpoint");

        if (!cJSON_IsString((cJSON *)hostname_item) || !cJSON_IsNumber((cJSON *)port_item) ||
                !cJSON_IsString((cJSON *)endpoint_item)) {
            continue;
        }
        if (strcmp(hostname_item->valuestring, hostname) == 0 && (uint16_t)port_item->valueint == port &&
                strcmp(endpoint_item->valuestring, endpoint) == 0) {
            return true;
        }
    }

    return false;
}

static esp_err_t mcp_mdns_append_self_device_if_needed(cJSON *devices, const mcp_mdns_query_config_t *config,
                                                       size_t *found)
{
    const mcp_mdns_service_info_t *self = config ? config->self : NULL;
    char hostname_local[96];
    char ip_buf[64];
    const char *hostname = NULL;
    const char *instance = NULL;
    const char *endpoint = NULL;
    const char *ip = NULL;
    esp_err_t err;

    if (!devices || !found || !self) {
        return ESP_OK;
    }

    hostname = (self->hostname && self->hostname[0]) ? self->hostname : config->default_hostname;
    instance = (self->instance_name && self->instance_name[0]) ? self->instance_name : "(unknown)";
    endpoint = (self->endpoint && self->endpoint[0]) ? self->endpoint : config->default_endpoint;
    if (!hostname || !hostname[0] || !endpoint || !endpoint[0] || self->port == 0) {
        return ESP_OK;
    }

    ip = mcp_mdns_get_self_ip_string(ip_buf, sizeof(ip_buf));
    if (mcp_mdns_devices_has_match(devices, hostname, self->port, endpoint)) {
        return ESP_OK;
    }

    snprintf(hostname_local, sizeof(hostname_local), "%s.local", hostname);
    err = mcp_mdns_append_device(devices, instance, hostname, ip, ip ? ip : hostname_local, self->port, endpoint);
    if (err == ESP_OK) {
        (*found)++;
    }
    return err;
}

static esp_err_t mdns_start_locked(mcp_mdns_handle_t handle)
{
    if (handle->started) {
        return ESP_OK;
    }
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        return err;
    }
    err = mdns_hostname_set(handle->config.hostname);
    if (err == ESP_OK) {
        err = mdns_instance_name_set(handle->config.instance_name);
    }
    if (err != ESP_OK) {
        mdns_free();
        return err;
    }
    handle->started = true;
    return ESP_OK;
}

esp_err_t mcp_mdns_create(const mcp_mdns_config_t *config, mcp_mdns_handle_t *out)
{
    if (!config || !out || !config->hostname || !config->hostname[0] || strlen(config->hostname) > 63 ||
            !config->instance_name || !config->instance_name[0] || strlen(config->instance_name) > 63 ||
            !config->endpoint || !config->endpoint[0] || strlen(config->endpoint) > 127 || !config->server_port ||
            !config->ctrl_port) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (atomic_flag_test_and_set(&sdk_reserved)) {
        return ESP_ERR_INVALID_STATE;
    }
    mcp_mdns_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        atomic_flag_clear(&sdk_reserved);
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    handle->config.hostname = strdup(config->hostname);
    handle->config.instance_name = strdup(config->instance_name);
    handle->config.endpoint = strdup(config->endpoint);
    handle->mutex = xSemaphoreCreateMutex();
    if (!handle->config.hostname || !handle->config.instance_name || !handle->config.endpoint || !handle->mutex) {
        mcp_mdns_delete(handle);
        return ESP_ERR_NO_MEM;
    }
    *out = handle;
    return ESP_OK;
}

esp_err_t mcp_mdns_get_config(mcp_mdns_handle_t handle, mcp_mdns_config_t *out)
{
    if (!handle || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = handle->config;
    return ESP_OK;
}

esp_err_t mcp_mdns_start(mcp_mdns_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    esp_err_t err = mdns_start_locked(handle);
    xSemaphoreGive(handle->mutex);
    return err;
}

esp_err_t mcp_mdns_add_service(mcp_mdns_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    esp_err_t err = mdns_start_locked(handle);
    if (err == ESP_OK && !handle->advertised) {
        mdns_txt_item_t txt = {.key = "endpoint", .value = handle->config.endpoint};
        err = mdns_service_add(handle->config.instance_name, MCP_MDNS_SERVICE_TYPE, MCP_MDNS_SERVICE_PROTO,
                               handle->config.server_port, &txt, 1);
        if (err == ESP_OK) {
            handle->advertised = true;
        }
    }
    xSemaphoreGive(handle->mutex);
    return err;
}

esp_err_t mcp_mdns_remove_service(mcp_mdns_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    esp_err_t err = handle->advertised ? mdns_service_remove(MCP_MDNS_SERVICE_TYPE, MCP_MDNS_SERVICE_PROTO) : ESP_OK;
    if (err == ESP_OK) {
        handle->advertised = false;
        if (handle->started) {
            mdns_free();
            handle->started = false;
        }
    }
    xSemaphoreGive(handle->mutex);
    return err;
}

esp_err_t mcp_mdns_delete(mcp_mdns_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    if (handle->started) {
        mdns_free();
    }
    if (handle->mutex) {
        vSemaphoreDelete(handle->mutex);
    }
    free((void *)handle->config.hostname);
    free((void *)handle->config.instance_name);
    free((void *)handle->config.endpoint);
    free(handle);
    atomic_flag_clear(&sdk_reserved);
    return ESP_OK;
}

esp_err_t mcp_mdns_query_devices(mcp_mdns_handle_t handle, uint32_t timeout_ms, bool include_self, cJSON **out)
{
    if (!handle || !out || !timeout_ms || timeout_ms > 10000) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (xSemaphoreTake(handle->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = mdns_start_locked(handle);
    mdns_result_t *results = NULL;
    cJSON *root = NULL, *devices = NULL;
    if (err == ESP_OK) {
        err = mdns_query_ptr(MCP_MDNS_SERVICE_TYPE, MCP_MDNS_SERVICE_PROTO, timeout_ms, 20, &results);
    }
    if (err != ESP_OK) {
        goto done;
    }
    root = cJSON_CreateObject();
    devices = root ? cJSON_AddArrayToObject(root, "devices") : NULL;
    if (!devices) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    size_t found = 0;
    for (mdns_result_t *result = results; result; result = result->next) {
        if (!include_self && result->hostname && !strcmp(result->hostname, handle->config.hostname)) {
            continue;
        }
        char ip[64];
        const char *address = mcp_mdns_pick_ip_string(result, ip, sizeof(ip));
        const char *endpoint = mcp_mdns_find_txt_value(result, "endpoint");
        err = mcp_mdns_append_device(devices, result->instance_name, result->hostname, address, NULL, result->port,
                                     endpoint && endpoint[0] ? endpoint : MCP_MDNS_DEFAULT_ENDPOINT);
        if (err != ESP_OK) {
            goto done;
        }
        ++found;
    }
    if (include_self && handle->advertised) {
        mcp_mdns_service_info_t self = {.hostname = handle->config.hostname,
                                        .instance_name = handle->config.instance_name,
                                        .endpoint = handle->config.endpoint,
                                        .port = handle->config.server_port
                                       };
        mcp_mdns_query_config_t config = {
            .self = &self, .default_hostname = self.hostname, .default_endpoint = self.endpoint
        };
        err = mcp_mdns_append_self_device_if_needed(devices, &config, &found);
        if (err != ESP_OK) {
            goto done;
        }
    }
    if (!cJSON_AddNumberToObject(root, "count", found)) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    *out = root;
    root = NULL;
done:
    mdns_query_results_free(results);
    cJSON_Delete(root);
    xSemaphoreGive(handle->mutex);
    return err;
}
