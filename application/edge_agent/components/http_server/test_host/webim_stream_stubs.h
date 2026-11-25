/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include "agent_host.h"
#include "cJSON.h"
#define HTTP_WEBIM_WS_CLIENTS 8
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define HTTPD_WS_CLIENT_WEBSOCKET 1
#define HTTPD_WS_TYPE_TEXT 1
typedef void *httpd_handle_t;
typedef bool *SemaphoreHandle_t;
int xSemaphoreTake(SemaphoreHandle_t lock, unsigned wait);
void xSemaphoreGive(SemaphoreHandle_t lock);
typedef struct {
    int type;
    uint8_t *payload;
    size_t len;
} httpd_ws_frame_t;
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
} http_server_ctx_t;
http_server_ctx_t *http_server_ctx(void);
esp_err_t httpd_queue_work(httpd_handle_t server, void (*callback)(void *), void *arg);
int httpd_ws_get_fd_info(httpd_handle_t server, int fd);
esp_err_t httpd_ws_send_frame_async(httpd_handle_t server, int fd, httpd_ws_frame_t *frame);
void http_server_webim_ws_fd_remove(int fd);
void httpd_sess_trigger_close(httpd_handle_t server, int fd);
size_t strlcpy(char *dst, const char *src, size_t size);
