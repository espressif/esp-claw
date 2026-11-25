/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Fake HTTP server sockets and mDNS SDK, with real service/protocol/runtime logic.
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/socket.h>
#include "esp_http_server.h"
#include "mdns.h"
struct host_server_s {
    httpd_uri_t uris[3];
    unsigned count;
};
static httpd_handle_t server;
static atomic_uint inflight, mdns_active;
static atomic_int peer = -1;
static atomic_bool fail_registration, fail_stop, fail_start;
static uint32_t last_task_caps;
uint32_t host_server_task_caps(void)
{
    return last_task_caps;
}

void host_server_fail_registration(void)
{
    atomic_store(&fail_registration, true);
}

void host_server_fail_stop(void)
{
    atomic_store(&fail_stop, true);
}

void host_server_fail_start(void)
{
    atomic_store(&fail_start, true);
}

typedef struct {
    const char *body, *session, *protocol, *origin;
    size_t consumed;
    int socket;
    host_response_t response;
} exchange_t;
esp_err_t httpd_start(httpd_handle_t *out, const httpd_config_t *config)
{
    assert(!server && config->recv_wait_timeout == 2);
    assert(config->stack_size == 12 * 1024);
    last_task_caps = config->task_caps;
    if (atomic_exchange(&fail_start, false)) {
        return ESP_ERR_NO_MEM;
    }
    *out = server = calloc(1, sizeof(*server));
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t httpd_stop(httpd_handle_t handle)
{
    if (atomic_exchange(&fail_stop, false)) {
        return ESP_FAIL;
    }
    while (atomic_load(&inflight)) {
        usleep(1000);
    }
    assert(handle == server);
    free(server);
    server = NULL;
    return ESP_OK;
}

esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *uri)
{
    if (atomic_exchange(&fail_registration, false)) {
        return ESP_FAIL;
    }
    assert(handle->count < 3);
    handle->uris[handle->count++] = *uri;
    return ESP_OK;
}

esp_err_t httpd_unregister_uri(httpd_handle_t handle, const char *uri)
{
    (void)handle;
    (void)uri;
    return ESP_OK;
}

int httpd_req_to_sockfd(httpd_req_t *request)
{
    return ((exchange_t *)request->test)->socket;
}

static const char *header(httpd_req_t *request, const char *name)
{
    exchange_t *e = request->test;
    if (!strcasecmp(name, "Origin")) {
        return e->origin;
    }
    if (!strcasecmp(name, "Mcp-Session-Id")) {
        return e->session;
    }
    if (!strcasecmp(name, "MCP-Protocol-Version")) {
        return e->protocol;
    }
    if (!strcasecmp(name, "Content-Type")) {
        return "application/json";
    }
    return NULL;
}

size_t httpd_req_get_hdr_value_len(httpd_req_t *request, const char *name)
{
    const char *value = header(request, name);
    return value ? strlen(value) : 0;
}

esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *request, const char *name, char *out, size_t capacity)
{
    const char *value = header(request, name);
    if (!value || strlen(value) >= capacity) {
        return ESP_FAIL;
    }
    strcpy(out, value);
    return ESP_OK;
}

int httpd_req_recv(httpd_req_t *request, char *out, size_t size)
{
    exchange_t *e = request->test;
    size_t left = strlen(e->body) - e->consumed;
    if (size > left) {
        size = left;
    }
    if (size > 31) {
        size = 31;
    }
    memcpy(out, e->body + e->consumed, size);
    e->consumed += size;
    return size;
}

esp_err_t httpd_resp_set_status(httpd_req_t *request, const char *status)
{
    ((exchange_t *)request->test)->response.status = atoi(status);
    return ESP_OK;
}

esp_err_t httpd_resp_set_type(httpd_req_t *request, const char *type)
{
    (void)request;
    (void)type;
    return ESP_OK;
}

esp_err_t httpd_resp_set_hdr(httpd_req_t *request, const char *name, const char *value)
{
    if (!strcasecmp(name, "Mcp-Session-Id")) {
        assert(strlen(value) < 33);
        strcpy(((exchange_t *)request->test)->response.session, value);
    }
    return ESP_OK;
}

esp_err_t httpd_resp_send(httpd_req_t *request, const char *body, int size)
{
    exchange_t *e = request->test;
    e->response.body = strndup(body ? body : "", size < 0 ? strlen(body) : (size_t)size);
    return ESP_OK;
}

bool host_server_inflight(void)
{
    return atomic_load(&inflight) > 0;
}

void host_server_disconnect(void)
{
    int fd = atomic_exchange(&peer, -1);
    if (fd >= 0) {
        close(fd);
    }
}

host_response_t host_server_request(httpd_method_t method, const char *body, const char *session, const char *protocol,
                                    const char *origin)
{
    assert(server);
    int sockets[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    atomic_store(&peer, sockets[1]);
    atomic_fetch_add(&inflight, 1);
    exchange_t exchange = {.body = body,
                           .session = session,
                           .protocol = protocol,
                           .origin = origin,
                           .socket = sockets[0],
                           .response.status = 200
                          };
    httpd_req_t request = {.method = method, .content_len = body ? strlen(body) : 0, .test = &exchange};
    bool found = false;
    for (unsigned i = 0; i < server->count; ++i) {
        if (server->uris[i].method == method) {
            request.user_ctx = server->uris[i].user_ctx;
            server->uris[i].handler(&request);
            found = true;
            break;
        }
    }
    assert(found);
    host_server_disconnect();
    close(sockets[0]);
    atomic_fetch_sub(&inflight, 1);
    return exchange.response;
}

unsigned host_mdns_active(void)
{
    return atomic_load(&mdns_active);
}

esp_err_t mdns_init(void)
{
    assert(!atomic_exchange(&mdns_active, 1));
    return ESP_OK;
}

void mdns_free(void)
{
    assert(atomic_exchange(&mdns_active, 0));
}

esp_err_t mdns_hostname_set(const char *name)
{
    assert(name && name[0]);
    return ESP_OK;
}

esp_err_t mdns_instance_name_set(const char *name)
{
    assert(name && name[0]);
    return ESP_OK;
}

esp_err_t mdns_service_add(const char *name, const char *type, const char *proto, uint16_t port, mdns_txt_item_t *txt,
                           size_t count)
{
    (void)type;
    (void)proto;
    assert(name && port && txt && count == 1);
    return ESP_OK;
}

esp_err_t mdns_service_remove(const char *type, const char *proto)
{
    (void)type;
    (void)proto;
    return ESP_OK;
}

esp_err_t mdns_query_ptr(const char *type, const char *proto, uint32_t timeout, size_t maximum, mdns_result_t **out)
{
    (void)type;
    (void)proto;
    assert(timeout && maximum == 20);
    mdns_result_t *r = calloc(1, sizeof(*r));
    assert(r);
    r->hostname = "other";
    r->instance_name = "Other";
    r->port = 18791;
    r->addr = calloc(1, sizeof(*r->addr));
    r->addr->addr.text = "2001:db8::1";
    *out = r;
    return ESP_OK;
}

void mdns_query_results_free(mdns_result_t *r)
{
    if (r) {
        free(r->addr);
        free(r);
    }
}
