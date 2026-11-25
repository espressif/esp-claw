/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct host_http_t *esp_http_client_handle_t;
typedef enum {HTTP_METHOD_GET, HTTP_METHOD_POST, HTTP_METHOD_PUT, HTTP_METHOD_PATCH, HTTP_METHOD_DELETE, HTTP_METHOD_HEAD} esp_http_client_method_t;
typedef enum {HTTP_EVENT_ON_HEADER, HTTP_EVENT_ON_HEADERS_COMPLETE, HTTP_EVENT_ON_DATA, HTTP_EVENT_DISCONNECTED} esp_http_client_event_id_t;
typedef struct {
    esp_http_client_event_id_t event_id;
    esp_http_client_handle_t client;
    void *user_data;
    const char *header_key, *header_value;
    void *data;
    int data_len;
} esp_http_client_event_t;
typedef struct {
    const char *url;
    esp_http_client_method_t method;
    esp_err_t (*event_handler)(esp_http_client_event_t *);
    void *user_data;
    int timeout_ms, buffer_size, buffer_size_tx;
    bool keep_alive_enable;
    esp_err_t (*crt_bundle_attach)(void *);
    bool disable_auto_redirect;
} esp_http_client_config_t;
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client);
esp_err_t esp_http_client_close(esp_http_client_handle_t client);
esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout);
esp_err_t esp_http_client_set_url(esp_http_client_handle_t client, const char *url);
esp_err_t esp_http_client_set_method(esp_http_client_handle_t client, esp_http_client_method_t method);
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t client, const char *body, int size);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value);
esp_err_t esp_http_client_perform(esp_http_client_handle_t client);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client);
int esp_http_client_get_status_code(esp_http_client_handle_t client);
unsigned host_http_active(void);
unsigned host_http_calls(void);

void host_http_pause_inspection(bool pause);
bool host_http_inspection_started(void);
esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_length);
int esp_http_client_write(esp_http_client_handle_t client, const char *data, int length);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client);
int esp_http_client_read(esp_http_client_handle_t client, char *data, int length);
