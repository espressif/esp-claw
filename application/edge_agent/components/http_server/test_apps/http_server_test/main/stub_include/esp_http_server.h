/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef void *httpd_handle_t;
typedef int httpd_err_code_t;
typedef struct {
    int content_len;
    const char *input;
    size_t cursor;
    void *user_ctx;
    const char *uri;
    const char *query;
    size_t fail_at;
    int fail_err;
} httpd_req_t;
typedef struct {
    const char *uri;
    int method;
    esp_err_t (*handler)(httpd_req_t *);
    void *user_ctx;
} httpd_uri_t;

#define HTTPD_SOCK_ERR_FAIL    -1
#define HTTPD_SOCK_ERR_TIMEOUT -3

esp_err_t httpd_resp_set_type(httpd_req_t *, const char *);
esp_err_t httpd_resp_set_hdr(httpd_req_t *, const char *, const char *);
esp_err_t httpd_resp_send_chunk(httpd_req_t *, const char *, size_t);
esp_err_t httpd_resp_send_500(httpd_req_t *);
size_t httpd_req_get_url_query_len(httpd_req_t *);
esp_err_t httpd_req_get_url_query_str(httpd_req_t *, char *, size_t);
esp_err_t httpd_query_key_value(const char *, const char *, char *, size_t);
int httpd_req_recv(httpd_req_t *, char *, size_t);

#define HTTP_GET    0
#define HTTP_POST   1
#define HTTP_DELETE 2
#define HTTPD_400_BAD_REQUEST           400
#define HTTPD_404_NOT_FOUND             404
#define HTTPD_408_REQ_TIMEOUT           408
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
esp_err_t httpd_resp_set_status(httpd_req_t *, const char *);
esp_err_t httpd_resp_send_err(httpd_req_t *, httpd_err_code_t, const char *);
esp_err_t httpd_resp_sendstr(httpd_req_t *, const char *);
esp_err_t httpd_req_async_handler_begin(httpd_req_t *, httpd_req_t **);
esp_err_t httpd_req_async_handler_complete(httpd_req_t *);
esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t *);
