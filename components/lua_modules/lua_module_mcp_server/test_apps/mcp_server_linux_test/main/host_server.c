/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Fake HTTP server sockets and mDNS SDK, with real service/protocol/runtime logic. */
#include "host_server.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "unity.h"

#define MCP_SRV_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

struct host_server_s {
    httpd_uri_t uris[3];
    unsigned count;
};

static httpd_handle_t s_server;
static atomic_uint s_inflight;
static atomic_uint s_mdns_active;
static atomic_int s_peer = -1;
static atomic_bool s_fail_registration;
static atomic_bool s_fail_stop;
static atomic_bool s_fail_start;
static uint32_t s_last_task_caps;
static const char *s_roots[CLAW_PATH_ROOT_MAX];
static atomic_llong s_time_bias;
static atomic_uint s_random_seq = 1;

const char *__real_claw_paths_get(claw_path_root_t root);
int64_t __real_esp_timer_get_time(void);

const char *__wrap_claw_paths_get(claw_path_root_t root)
{
    if (root >= 0 && root < CLAW_PATH_ROOT_MAX && s_roots[root]) {
        return s_roots[root];
    }
    return __real_claw_paths_get(root);
}

void host_set_path_root(claw_path_root_t root, const char *path)
{
    if (root >= 0 && root < CLAW_PATH_ROOT_MAX) {
        s_roots[root] = path;
    }
}

int64_t __wrap_esp_timer_get_time(void)
{
    return __real_esp_timer_get_time() + atomic_load(&s_time_bias);
}

void host_advance_time(int64_t us)
{
    atomic_fetch_add(&s_time_bias, us);
}

void __wrap_esp_fill_random(void *data, size_t size)
{
    unsigned char *bytes = data;
    uint32_t seq = atomic_fetch_add(&s_random_seq, 1);
    for (size_t i = 0; i < size; ++i) {
        bytes[i] = (unsigned char)(seq + i);
    }
}

void host_server_reset(void)
{
    s_server = NULL;
    atomic_store(&s_inflight, 0);
    atomic_store(&s_mdns_active, 0);
    atomic_store(&s_peer, -1);
    atomic_store(&s_fail_registration, false);
    atomic_store(&s_fail_stop, false);
    atomic_store(&s_fail_start, false);
    s_last_task_caps = 0;
    atomic_store(&s_time_bias, 0);
    atomic_store(&s_random_seq, 1);
}

uint32_t host_server_task_caps(void)
{
    return s_last_task_caps;
}

void host_server_fail_registration(void)
{
    atomic_store(&s_fail_registration, true);
}

void host_server_fail_stop(void)
{
    atomic_store(&s_fail_stop, true);
}

void host_server_fail_start(void)
{
    atomic_store(&s_fail_start, true);
}

typedef struct {
    const char *body;
    const char *session;
    const char *protocol;
    const char *origin;
    size_t consumed;
    int socket;
    host_response_t response;
} exchange_t;

esp_err_t __wrap_httpd_start(httpd_handle_t *out, const httpd_config_t *config)
{
    TEST_ASSERT_NULL(s_server);
    TEST_ASSERT_EQUAL(2, config->recv_wait_timeout);
    TEST_ASSERT_EQUAL(12 * 1024, config->stack_size);
    s_last_task_caps = config->task_caps;
    if (atomic_exchange(&s_fail_start, false)) {
        return ESP_ERR_NO_MEM;
    }
    *out = s_server = calloc(1, sizeof(*s_server));
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t __wrap_httpd_stop(httpd_handle_t handle)
{
    if (atomic_exchange(&s_fail_stop, false)) {
        return ESP_FAIL;
    }
    while (atomic_load(&s_inflight)) {
        MCP_SRV_DELAY_MS(1);
    }
    TEST_ASSERT_EQUAL_PTR(s_server, handle);
    free(s_server);
    s_server = NULL;
    return ESP_OK;
}

esp_err_t __wrap_httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *uri)
{
    if (atomic_exchange(&s_fail_registration, false)) {
        return ESP_FAIL;
    }
    TEST_ASSERT_TRUE(handle->count < 3);
    handle->uris[handle->count++] = *uri;
    return ESP_OK;
}

esp_err_t __wrap_httpd_unregister_uri(httpd_handle_t handle, const char *uri)
{
    (void)handle;
    (void)uri;
    return ESP_OK;
}

int __wrap_httpd_req_to_sockfd(httpd_req_t *request)
{
    return ((exchange_t *)request->test)->socket;
}

static const char *lookup_header(httpd_req_t *request, const char *name)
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

size_t __wrap_httpd_req_get_hdr_value_len(httpd_req_t *request, const char *name)
{
    const char *value = lookup_header(request, name);
    return value ? strlen(value) : 0;
}

esp_err_t __wrap_httpd_req_get_hdr_value_str(httpd_req_t *request, const char *name, char *out, size_t capacity)
{
    const char *value = lookup_header(request, name);
    if (!value || strlen(value) >= capacity) {
        return ESP_FAIL;
    }
    strcpy(out, value);
    return ESP_OK;
}

int __wrap_httpd_req_recv(httpd_req_t *request, char *out, size_t size)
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
    return (int)size;
}

esp_err_t __wrap_httpd_resp_set_status(httpd_req_t *request, const char *status)
{
    ((exchange_t *)request->test)->response.status = atoi(status);
    return ESP_OK;
}

esp_err_t __wrap_httpd_resp_set_type(httpd_req_t *request, const char *type)
{
    (void)request;
    (void)type;
    return ESP_OK;
}

esp_err_t __wrap_httpd_resp_set_hdr(httpd_req_t *request, const char *name, const char *value)
{
    if (!strcasecmp(name, "Mcp-Session-Id")) {
        TEST_ASSERT_TRUE(strlen(value) < 33);
        strcpy(((exchange_t *)request->test)->response.session, value);
    }
    return ESP_OK;
}

esp_err_t __wrap_httpd_resp_send(httpd_req_t *request, const char *body, int size)
{
    exchange_t *e = request->test;
    e->response.body = strndup(body ? body : "", size < 0 ? strlen(body) : (size_t)size);
    return ESP_OK;
}

bool host_server_inflight(void)
{
    return atomic_load(&s_inflight) > 0;
}

void host_server_disconnect(void)
{
    int fd = atomic_exchange(&s_peer, -1);
    if (fd >= 0) {
        close(fd);
    }
}

host_response_t host_server_request(httpd_method_t method, const char *body, const char *session,
                                    const char *protocol, const char *origin)
{
    TEST_ASSERT_NOT_NULL(s_server);
    int sockets[2];
    TEST_ASSERT_EQUAL(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    atomic_store(&s_peer, sockets[1]);
    atomic_fetch_add(&s_inflight, 1);
    exchange_t exchange = {
        .body = body,
        .session = session,
        .protocol = protocol,
        .origin = origin,
        .socket = sockets[0],
        .response.status = 200,
    };
    httpd_req_t request = {
        .method = method,
        .content_len = body ? strlen(body) : 0,
        .test = &exchange,
    };
    bool found = false;
    for (unsigned i = 0; i < s_server->count; ++i) {
        if (s_server->uris[i].method == method) {
            request.user_ctx = s_server->uris[i].user_ctx;
            s_server->uris[i].handler(&request);
            found = true;
            break;
        }
    }
    TEST_ASSERT_TRUE(found);
    host_server_disconnect();
    close(sockets[0]);
    atomic_fetch_sub(&s_inflight, 1);
    return exchange.response;
}

unsigned host_mdns_active(void)
{
    return atomic_load(&s_mdns_active);
}

esp_err_t mdns_init(void)
{
    TEST_ASSERT_EQUAL_UINT(0, atomic_exchange(&s_mdns_active, 1));
    return ESP_OK;
}

void mdns_free(void)
{
    TEST_ASSERT_EQUAL_UINT(1, atomic_exchange(&s_mdns_active, 0));
}

esp_err_t mdns_hostname_set(const char *name)
{
    TEST_ASSERT_TRUE(name && name[0]);
    return ESP_OK;
}

esp_err_t mdns_instance_name_set(const char *name)
{
    TEST_ASSERT_TRUE(name && name[0]);
    return ESP_OK;
}

esp_err_t mdns_service_add(const char *name, const char *type, const char *proto, uint16_t port,
                           mdns_txt_item_t *txt, size_t count)
{
    (void)type;
    (void)proto;
    TEST_ASSERT_TRUE(name && port && txt && count == 1);
    return ESP_OK;
}

esp_err_t mdns_service_remove(const char *type, const char *proto)
{
    (void)type;
    (void)proto;
    return ESP_OK;
}

esp_err_t mdns_query_ptr(const char *type, const char *proto, uint32_t timeout, size_t maximum,
                         mdns_result_t **out)
{
    (void)type;
    (void)proto;
    TEST_ASSERT_TRUE(timeout && maximum == 20);
    mdns_result_t *r = calloc(1, sizeof(*r));
    TEST_ASSERT_NOT_NULL(r);
    r->hostname = "other";
    r->instance_name = "Other";
    r->port = 18791;
    r->addr = calloc(1, sizeof(*r->addr));
    TEST_ASSERT_NOT_NULL(r->addr);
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
