/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "sdkconfig.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "http_server.h"

#define HTTP_SERVER_CTRL_PORT         32769
#define HTTP_SERVER_SCRATCH_SIZE      4096
#define HTTP_SERVER_PATH_MAX          256
#define HTTP_SERVER_UPLOAD_MAX_SIZE   (64 * 1024 * 1024)

#define HTTP_WEBIM_RECEIPTS 16
#define HTTP_WEBIM_WS_CLIENTS CONFIG_APP_HTTP_WS_CLIENTS
struct http_webim_stream_t;
typedef struct {
    char message_id[65];
    char session[33];
    char *text;
    uint32_t session_id;
} http_webim_receipt_t;

typedef struct {
    SemaphoreHandle_t webim_lock;
    httpd_handle_t webim_server;
    struct {
        int fd;
        uint32_t generation, session_id;
        char session[33];
    } webim_clients[HTTP_WEBIM_WS_CLIENTS];
    struct http_webim_stream_t *webim_stream;
    atomic_bool webim_stream_gap;
    uint32_t webim_generation;
    size_t webim_work_count;
    http_webim_receipt_t webim_receipts[HTTP_WEBIM_RECEIPTS];
    size_t webim_receipt_next;
    httpd_handle_t server;
    // One discovery worker owns its async request; shutdown waits before stopping HTTPD.
    atomic_bool llm_models_busy;
    atomic_bool llm_models_stopping;
    app_config_handle_t settings;
    char boot_id[17];
    char storage_base_path[HTTP_SERVER_PATH_MAX];
    const char *board_name;
    http_server_services_t services;
    http_server_runtime_lease_t runtime;
    const http_server_runtime_t *_Atomic services_view;
} http_server_ctx_t;

typedef struct {
    bool active;
    bool configured;
    bool completed;
    bool persisted;
    char session_key[64];
    char status[32];
    char message[160];
    char qr_data_url[256];
    char account_id[64];
    char user_id[96];
    char token[256];
    char base_url[160];
} http_server_wechat_login_status_t;

http_server_ctx_t *http_server_ctx(void);

char *http_server_alloc_scratch_buffer(void);
bool http_server_path_is_safe(const char *path);
void http_server_url_decode_inplace(char *value);
/* Copy the path part of a request URI, without query or fragment, and percent-decode it */
esp_err_t http_server_uri_path_copy(const char *uri, char *path, size_t path_size);
esp_err_t http_server_query_get(httpd_req_t *req, const char *key, char *value, size_t value_size);
esp_err_t http_server_send_embedded_file(httpd_req_t *req,
                                         const uint8_t *start,
                                         const uint8_t *end,
                                         const char *content_type);
void http_server_json_add_string(cJSON *root, const char *key, const char *value);
esp_err_t http_server_send_json_response(httpd_req_t *req, cJSON *root);
esp_err_t http_server_parse_json_body(httpd_req_t *req, cJSON **out_root);
// Reads a non-empty body of at most max_bytes as a NUL-terminated heap string owned by the caller.
esp_err_t http_server_read_body(httpd_req_t *req, size_t max_bytes, char **out_body);
void http_server_json_read_string(cJSON *root, const char *key, char *buffer, size_t buffer_size);
esp_err_t http_server_resolve_storage_path(const char *relative_path, char *full_path, size_t full_path_size);
bool http_server_build_child_relative_path(const char *base_path,
                                           const char *entry_name,
                                           char *out_path,
                                           size_t out_path_size);

esp_err_t http_server_register_assets_routes(httpd_handle_t server);
esp_err_t http_server_register_config_routes(httpd_handle_t server);
esp_err_t http_server_register_llm_routes(httpd_handle_t server);
void http_server_llm_stop(void);
esp_err_t http_server_register_status_routes(httpd_handle_t server);
esp_err_t http_server_register_files_routes(httpd_handle_t server);
#if CONFIG_APP_LUA_MODULE_HTTP_SERVER
esp_err_t http_server_register_lua_app_routes(httpd_handle_t server);
#endif
#if CONFIG_APP_EVENT_ROUTER
esp_err_t http_server_register_automation_routes(httpd_handle_t server);
#endif
#if CONFIG_APP_PKG
esp_err_t http_server_register_skills_lab_routes(httpd_handle_t server);
#endif
esp_err_t http_server_register_wechat_routes(httpd_handle_t server);
esp_err_t http_server_register_webim_routes(httpd_handle_t server);
void http_server_webim_ws_fd_remove(int fd);
esp_err_t http_server_captive_404_handler(httpd_req_t *req, httpd_err_code_t error);

esp_err_t http_server_register_webim_session_routes(httpd_handle_t server);
esp_err_t http_server_webim_send_session(httpd_req_t *req);
esp_err_t http_server_webim_error(httpd_req_t *req, esp_err_t err);

void http_server_webim_stop(void);

// Borrowed descriptor must have static lifetime. Protects service handles during shutdown.
esp_err_t http_server_register_runtime_route(httpd_handle_t server, const httpd_uri_t *route);
// Each non-NULL acquire needs one release; http_server_runtime() is valid only in between.
const http_server_runtime_t *http_server_runtime_acquire(void);
void http_server_runtime_release(void);
const http_server_runtime_t *http_server_runtime(void);

esp_err_t http_server_webim_stream_start(void);
esp_err_t http_server_webim_stream_bind(agent_host_handle_t agent);
void http_server_webim_stream_unbind(agent_host_handle_t agent);
void http_server_webim_stream_delete(void);
