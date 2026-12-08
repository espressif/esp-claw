/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "agent_host.h"
#include "cJSON.h"

#define HTTP_WEBIM_WS_CLIENTS 8
#define pdTRUE                1
#define portMAX_DELAY         UINT32_MAX
#define HTTPD_WS_CLIENT_WEBSOCKET 1
#define HTTPD_WS_TYPE_TEXT    1

// Alias mutex and esp_timer symbols in the webim stream TU to synthetic doubles so IDF FreeRTOS/timer stay intact.
#define SemaphoreHandle_t     webim_fake_sem_t
#define xSemaphoreTake        webim_fake_sem_take
#define xSemaphoreGive        webim_fake_sem_give
#define esp_timer_handle_t    webim_fake_timer_handle_t
#define esp_timer_create_args_t webim_fake_timer_create_args_t
#define esp_timer_get_time    webim_fake_timer_get_time
#define esp_timer_create      webim_fake_timer_create
#define esp_timer_start_periodic webim_fake_timer_start_periodic
#define esp_timer_stop        webim_fake_timer_stop
#define esp_timer_delete      webim_fake_timer_delete

typedef void *httpd_handle_t;
typedef bool *SemaphoreHandle_t;
typedef struct host_timer_t *esp_timer_handle_t;
typedef struct {
    void (*callback)(void *);
    void *arg;
    const char *name;
    bool skip_unhandled_events;
} esp_timer_create_args_t;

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

static int xSemaphoreTake(SemaphoreHandle_t lock, unsigned wait);
static void xSemaphoreGive(SemaphoreHandle_t lock);
static int64_t esp_timer_get_time(void);
static esp_err_t esp_timer_create(const esp_timer_create_args_t *config, esp_timer_handle_t *out);
static esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t delay);
static esp_err_t esp_timer_stop(esp_timer_handle_t timer);
static esp_err_t esp_timer_delete(esp_timer_handle_t timer);

static http_server_ctx_t *http_server_ctx(void);
static esp_err_t httpd_queue_work(httpd_handle_t server, void (*callback)(void *), void *arg);
static int httpd_ws_get_fd_info(httpd_handle_t server, int fd);
static esp_err_t httpd_ws_send_frame_async(httpd_handle_t server, int fd, httpd_ws_frame_t *frame);
static void http_server_webim_ws_fd_remove(int fd);
static void httpd_sess_trigger_close(httpd_handle_t server, int fd);
