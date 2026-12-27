/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mcp_server_fake.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_netif.h"
#include "mdns.h"

#define MCP_SERVER_FAKE_MAX_URIS     3
// Short reads make the server loop over httpd_req_recv() like a real socket.
#define MCP_SERVER_FAKE_RECV_CHUNK   31
#define MCP_SERVER_FAKE_PATH_BYTES   256
#define MCP_SERVER_FAKE_OK_STATUS    200
#define MCP_SERVER_FAKE_PEER_PORT    18791
#define MCP_SERVER_FAKE_PEER_ADDRESS "2001:db8::1"
#define MCP_SERVER_FAKE_WORKSPACE    "/mcp/"

typedef struct {
    httpd_uri_t uris[MCP_SERVER_FAKE_MAX_URIS];
    unsigned count;
} mcp_fake_httpd_t;

typedef struct {
    const char *body;
    const char *session;
    const char *protocol;
    const char *origin;
    size_t consumed;
    mcp_server_fake_response_t response;
} mcp_fake_exchange_t;

typedef struct {
    mcp_fake_httpd_t *httpd;
    httpd_config_t config;
    atomic_bool fail_start;
    atomic_bool fail_registration;
    atomic_bool fail_stop;
    atomic_bool mdns_active;
    atomic_bool rename_pending;
    char rename_target[MCP_SERVER_FAKE_PATH_BYTES];
    _Atomic int64_t time_offset_us;
} mcp_fake_state_t;

static mcp_fake_state_t s_fake;

int __real_rename(const char *source, const char *target);
int64_t __real_esp_timer_get_time(void);

void mcp_server_fake_reset(void)
{
    atomic_store(&s_fake.fail_start, false);
    atomic_store(&s_fake.fail_registration, false);
    atomic_store(&s_fake.fail_stop, false);
    atomic_store(&s_fake.rename_pending, false);
    memset(&s_fake.config, 0, sizeof(s_fake.config));
}

void mcp_server_fake_fail(mcp_server_fake_fault_t fault)
{
    switch (fault) {
    case MCP_SERVER_FAKE_FAIL_START:
        atomic_store(&s_fake.fail_start, true);
        break;
    case MCP_SERVER_FAKE_FAIL_REGISTRATION:
        atomic_store(&s_fake.fail_registration, true);
        break;
    case MCP_SERVER_FAKE_FAIL_STOP:
        atomic_store(&s_fake.fail_stop, true);
        break;
    }
}

void mcp_server_fake_fail_rename(const char *target)
{
    snprintf(s_fake.rename_target, sizeof(s_fake.rename_target), "%s", target);
    atomic_store(&s_fake.rename_pending, true);
}

bool mcp_server_fake_rename_pending(void)
{
    return atomic_load(&s_fake.rename_pending);
}

const httpd_config_t *mcp_server_fake_config(void)
{
    return &s_fake.config;
}

bool mcp_server_fake_mdns_active(void)
{
    return atomic_load(&s_fake.mdns_active);
}

void mcp_server_fake_advance_time(int64_t us)
{
    atomic_fetch_add(&s_fake.time_offset_us, us);
}

int __wrap_rename(const char *source, const char *target)
{
    if (atomic_load(&s_fake.rename_pending) && !strcmp(target, s_fake.rename_target) &&
            strstr(source, MCP_SERVER_FAKE_WORKSPACE)) {
        atomic_store(&s_fake.rename_pending, false);
        errno = EIO;
        return -1;
    }
    return __real_rename(source, target);
}

int64_t __wrap_esp_timer_get_time(void)
{
    return __real_esp_timer_get_time() + atomic_load(&s_fake.time_offset_us);
}

esp_err_t __wrap_httpd_start(httpd_handle_t *handle, const httpd_config_t *config)
{
    s_fake.config = *config;
    if (s_fake.httpd) {
        return ESP_ERR_INVALID_STATE;
    }
    if (atomic_exchange(&s_fake.fail_start, false)) {
        return ESP_ERR_NO_MEM;
    }
    s_fake.httpd = calloc(1, sizeof(*s_fake.httpd));
    *handle = s_fake.httpd;
    return s_fake.httpd ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t __wrap_httpd_stop(httpd_handle_t handle)
{
    if (atomic_exchange(&s_fake.fail_stop, false)) {
        return ESP_FAIL;
    }
    if (!handle || handle != s_fake.httpd) {
        return ESP_ERR_INVALID_ARG;
    }
    free(s_fake.httpd);
    s_fake.httpd = NULL;
    return ESP_OK;
}

esp_err_t __wrap_httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *uri)
{
    mcp_fake_httpd_t *httpd = handle;
    if (atomic_exchange(&s_fake.fail_registration, false)) {
        return ESP_FAIL;
    }
    if (!httpd || httpd->count >= MCP_SERVER_FAKE_MAX_URIS) {
        return ESP_ERR_HTTPD_HANDLERS_FULL;
    }
    httpd->uris[httpd->count++] = *uri;
    return ESP_OK;
}

static const char *request_header(httpd_req_t *request, const char *name)
{
    const mcp_fake_exchange_t *exchange = request->aux;
    if (!strcasecmp(name, "Origin")) {
        return exchange->origin;
    }
    if (!strcasecmp(name, "Mcp-Session-Id")) {
        return exchange->session;
    }
    if (!strcasecmp(name, "MCP-Protocol-Version")) {
        return exchange->protocol;
    }
    if (!strcasecmp(name, "Content-Type")) {
        return "application/json";
    }
    return NULL;
}

size_t __wrap_httpd_req_get_hdr_value_len(httpd_req_t *request, const char *name)
{
    const char *value = request_header(request, name);
    return value ? strlen(value) : 0;
}

esp_err_t __wrap_httpd_req_get_hdr_value_str(httpd_req_t *request, const char *name, char *out, size_t capacity)
{
    const char *value = request_header(request, name);
    if (!value) {
        return ESP_ERR_NOT_FOUND;
    }
    if (strlen(value) >= capacity) {
        return ESP_ERR_HTTPD_RESULT_TRUNC;
    }
    strcpy(out, value);
    return ESP_OK;
}

int __wrap_httpd_req_recv(httpd_req_t *request, char *out, size_t size)
{
    mcp_fake_exchange_t *exchange = request->aux;
    size_t left = strlen(exchange->body) - exchange->consumed;
    size = size < left ? size : left;
    size = size < MCP_SERVER_FAKE_RECV_CHUNK ? size : MCP_SERVER_FAKE_RECV_CHUNK;
    memcpy(out, exchange->body + exchange->consumed, size);
    exchange->consumed += size;
    return (int)size;
}

esp_err_t __wrap_httpd_resp_set_status(httpd_req_t *request, const char *status)
{
    ((mcp_fake_exchange_t *)request->aux)->response.status = atoi(status);
    return ESP_OK;
}

esp_err_t __wrap_httpd_resp_set_type(httpd_req_t *request, const char *type)
{
    return ESP_OK;
}

esp_err_t __wrap_httpd_resp_set_hdr(httpd_req_t *request, const char *field, const char *value)
{
    mcp_fake_exchange_t *exchange = request->aux;
    if (!strcasecmp(field, "Mcp-Session-Id")) {
        snprintf(exchange->response.session, sizeof(exchange->response.session), "%s", value);
    }
    return ESP_OK;
}

esp_err_t __wrap_httpd_resp_send(httpd_req_t *request, const char *body, ssize_t size)
{
    mcp_fake_exchange_t *exchange = request->aux;
    size_t length = size < 0 ? strlen(body) : (size_t)size;
    free(exchange->response.body);
    exchange->response.body = strndup(body ? body : "", length);
    return exchange->response.body ? ESP_OK : ESP_ERR_NO_MEM;
}

mcp_server_fake_response_t mcp_server_fake_request(httpd_method_t method, const char *body, const char *session,
                                                   const char *protocol, const char *origin)
{
    mcp_fake_exchange_t exchange = {
        .body = body ? body : "", .session = session, .protocol = protocol, .origin = origin,
        .response.status = MCP_SERVER_FAKE_OK_STATUS,
    };
    httpd_req_t request = {.method = method, .content_len = strlen(exchange.body), .aux = &exchange};
    mcp_fake_httpd_t *httpd = s_fake.httpd;
    for (unsigned i = 0; httpd && i < httpd->count; ++i) {
        if (httpd->uris[i].method == method) {
            request.handle = httpd;
            request.user_ctx = httpd->uris[i].user_ctx;
            httpd->uris[i].handler(&request);
            return exchange.response;
        }
    }
    exchange.response.status = 0;
    return exchange.response;
}

esp_err_t __wrap_mdns_init(void)
{
    return atomic_exchange(&s_fake.mdns_active, true) ? ESP_ERR_INVALID_STATE : ESP_OK;
}

void __wrap_mdns_free(void)
{
    atomic_store(&s_fake.mdns_active, false);
}

esp_err_t __wrap_mdns_hostname_set(const char *hostname)
{
    return hostname && hostname[0] ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t __wrap_mdns_instance_name_set(const char *instance_name)
{
    return instance_name && instance_name[0] ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t __wrap_mdns_service_add(const char *instance_name, const char *service_type, const char *proto,
                                  uint16_t port, mdns_txt_item_t txt[], size_t num_items)
{
    return instance_name && port ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t __wrap_mdns_service_remove(const char *service_type, const char *proto)
{
    return ESP_OK;
}

// One peer advertising on IPv6, next to the device itself.
esp_err_t __wrap_mdns_query_ptr(const char *service_type, const char *proto, uint32_t timeout, size_t max_results,
                                mdns_result_t **results)
{
    mdns_result_t *result = calloc(1, sizeof(*result));
    mdns_ip_addr_t *address = calloc(1, sizeof(*address));
    if (!result || !address) {
        free(result);
        free(address);
        return ESP_ERR_NO_MEM;
    }
    result->hostname = "other";
    result->instance_name = "Other";
    result->port = MCP_SERVER_FAKE_PEER_PORT;
    address->addr.type = ESP_IPADDR_TYPE_V6;
    esp_netif_str_to_ip6(MCP_SERVER_FAKE_PEER_ADDRESS, &address->addr.u_addr.ip6);
    result->addr = address;
    *results = result;
    return ESP_OK;
}

void __wrap_mdns_query_results_free(mdns_result_t *results)
{
    if (results) {
        free(results->addr);
        free(results);
    }
}
