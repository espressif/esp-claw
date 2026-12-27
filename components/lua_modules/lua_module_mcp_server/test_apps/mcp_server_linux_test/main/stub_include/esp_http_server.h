/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_heap_caps.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct host_server_s *httpd_handle_t;
typedef enum { HTTP_POST, HTTP_GET, HTTP_DELETE } httpd_method_t;

typedef struct {
    void *user_ctx;
    httpd_method_t method;
    size_t content_len;
    void *test;
} httpd_req_t;

typedef struct {
    const char *uri;
    httpd_method_t method;
    esp_err_t (*handler)(httpd_req_t *);
    void *user_ctx;
} httpd_uri_t;

typedef struct {
    uint16_t server_port;
    uint16_t ctrl_port;
    unsigned max_uri_handlers;
    unsigned stack_size;
    unsigned recv_wait_timeout;
    unsigned send_wait_timeout;
    uint32_t task_caps;
} httpd_config_t;

#define HTTPD_DEFAULT_CONFIG()                                                                 \
    {                                                                                          \
        .server_port = 80, .ctrl_port = 32768, .task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT \
    }
#define HTTPD_RESP_USE_STRLEN (-1)

esp_err_t httpd_start(httpd_handle_t *out, const httpd_config_t *config);
esp_err_t httpd_stop(httpd_handle_t handle);
esp_err_t httpd_register_uri_handler(httpd_handle_t handle, const httpd_uri_t *uri);
esp_err_t httpd_unregister_uri(httpd_handle_t handle, const char *uri);
int httpd_req_to_sockfd(httpd_req_t *request);
size_t httpd_req_get_hdr_value_len(httpd_req_t *request, const char *name);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *request, const char *name, char *out, size_t capacity);
int httpd_req_recv(httpd_req_t *request, char *out, size_t size);
esp_err_t httpd_resp_set_status(httpd_req_t *request, const char *status);
esp_err_t httpd_resp_set_type(httpd_req_t *request, const char *type);
esp_err_t httpd_resp_set_hdr(httpd_req_t *request, const char *name, const char *value);
esp_err_t httpd_resp_send(httpd_req_t *request, const char *body, int size);

typedef struct {
    char *body;
    char session[33];
    int status;
} host_response_t;

host_response_t host_server_request(httpd_method_t method, const char *body, const char *session,
                                    const char *protocol, const char *origin);
void host_server_disconnect(void);
bool host_server_inflight(void);
uint32_t host_server_task_caps(void);

#ifdef __cplusplus
}
#endif
