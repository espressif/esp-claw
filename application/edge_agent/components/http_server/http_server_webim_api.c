/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/time.h>
#include "claw_im_local.h"
#include "claw_im_catalog.h"
#include "claw_im_session.h"
#include "claw_im_gateway.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define WEBIM_WS_CLIENTS CONFIG_APP_HTTP_WS_CLIENTS
#define WEBIM_WS_WORK_MAX CONFIG_APP_HTTP_WS_CLIENTS
#define WEBIM_WS_IO_TIMEOUT_S 1

typedef struct {
    httpd_handle_t server;
    int fd;
    uint32_t generation;
    char *json;
} webim_notice_t;

static void notify_client(void *arg)
{
    webim_notice_t *job = arg;
    http_server_ctx_t *ctx = http_server_ctx();
    bool valid = false;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        if (ctx->webim_clients[i].fd == job->fd && ctx->webim_clients[i].generation == job->generation && ctx->webim_server == job->server) {
            valid = true;
        }
    }
    if (ctx->webim_work_count) {
        ctx->webim_work_count--;
    }
    xSemaphoreGive(ctx->webim_lock);
    if (valid && job->json && httpd_ws_get_fd_info(job->server, job->fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        httpd_ws_frame_t packet = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)job->json, .len = strlen(job->json)};
        if (httpd_ws_send_frame_async(job->server, job->fd, &packet) != ESP_OK) {
            http_server_webim_ws_fd_remove(job->fd);
            (void)httpd_sess_trigger_close(job->server, job->fd);
        }
    }
    free(job->json);
    free(job);
}

static char *dup_text(const char *text)
{
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (copy) {
        memcpy(copy, text, length + 1);
    }
    return copy;
}

static void queue_webim_json(const char *json, const char *session)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (!json || !ctx->webim_lock) {
        return;
    }
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    for (size_t i = 0; ctx->webim_server && i < WEBIM_WS_CLIENTS && ctx->webim_work_count < WEBIM_WS_WORK_MAX; i++) {
        if (ctx->webim_clients[i].fd < 0 || (session && strcmp(ctx->webim_clients[i].session, session))) {
            continue;
        }
        webim_notice_t *job = calloc(1, sizeof(*job));
        if (!job) {
            ESP_LOGW("http_webim", "No memory for notification");
            break;
        }
        job->json = dup_text(json);
        if (!job->json) {
            free(job);
            ESP_LOGW("http_webim", "No memory for notification");
            break;
        }
        job->server = ctx->webim_server;
        job->fd = ctx->webim_clients[i].fd;
        job->generation = ctx->webim_clients[i].generation;
        if (httpd_queue_work(ctx->webim_server, notify_client, job) != ESP_OK) {
            free(job->json);
            free(job);
            break;
        }
        ctx->webim_work_count++;
    }
    xSemaphoreGive(ctx->webim_lock);
}

static void catalog_changed(void *arg)
{
    (void)arg;
    queue_webim_json("{\"type\":\"sessions.changed\"}", NULL);
}

static void notice_arrived(const claw_im_catalog_notice_t *notice, void *arg)
{
    (void)arg;
    if (!notice || !notice->text || !notice->session[0]) {
        return;
    }
    cJSON *root = cJSON_CreateObject();
    char *json = NULL;
    if (root && cJSON_AddStringToObject(root, "type", "webim.notice") &&
            cJSON_AddStringToObject(root, "session", notice->session) &&
            cJSON_AddNumberToObject(root, "id", notice->id) &&
            cJSON_AddStringToObject(root, "text", notice->text) &&
            cJSON_AddNumberToObject(root, "after", notice->after)) {
        json = cJSON_PrintUnformatted(root);
    }
    cJSON_Delete(root);
    if (json) {
        queue_webim_json(json, notice->session);
        free(json);
    }
}

static esp_err_t outbound(const claw_im_gateway_message_t *message, void *arg)
{
    (void)arg;
    if (!message || !message->channel || strcmp(message->channel, "web") != 0) {
        return ESP_OK;
    }
    const http_server_runtime_t *runtime = http_server_runtime_acquire();
    if (!runtime) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_im_catalog_deliver(runtime->catalog, message);
    http_server_runtime_release();
    return err;
}

void http_server_webim_ws_fd_remove(int fd)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) {
        return;
    }
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        if (ctx->webim_clients[i].fd == fd) {
            ctx->webim_clients[i].fd = -1;
        }
    }
    xSemaphoreGive(ctx->webim_lock);
}

void http_server_webim_stop(void)
{
    const http_server_runtime_t *runtime = http_server_runtime_acquire();
    if (runtime) {
        http_server_webim_stream_unbind(runtime->agent);
        claw_im_catalog_set_change_callback(runtime->catalog, NULL, NULL);
        claw_im_catalog_set_notice_callback(runtime->catalog, NULL, NULL);
        http_server_runtime_release();
    }
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) {
        return;
    }
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    ctx->webim_server = NULL;
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        ctx->webim_clients[i].fd = -1;
    }
    xSemaphoreGive(ctx->webim_lock);
}

esp_err_t http_server_webim_bind_im(void)
{
    const http_server_runtime_t *runtime = http_server_runtime_acquire();
    if (!runtime) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_im_catalog_set_change_callback(runtime->catalog, catalog_changed, NULL);
    claw_im_catalog_set_notice_callback(runtime->catalog, notice_arrived, NULL);
    esp_err_t err = claw_im_local_register_cb(runtime->local, outbound, NULL);
    if (err == ESP_OK) {
        err = http_server_webim_stream_bind(runtime->agent);
    }
    http_server_runtime_release();
    return err;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return http_server_webim_error(req, ESP_ERR_NO_MEM);
    }
    cJSON_AddBoolToObject(root, "bound", claw_im_gateway_channel_is_available(http_server_runtime()->gateway, "web"));
    cJSON_AddStringToObject(root, "boot_id", http_server_ctx()->boot_id);
    return http_server_send_json_response(req, root);
}

static int ws_send(httpd_handle_t server, int fd, const char *data, size_t length, int flags)
{
    (void)server;
    int sent = send(fd, data, length, flags);
    if (sent < 0 || (size_t)sent != length) {
        // The SDK treats short writes as success; a partial frame cannot be reused.
        ESP_LOGW("http_webim", "WS send failed: fd=%d sent=%d errno=%d", fd, sent, sent < 0 ? errno : 0);
        (void)shutdown(fd, SHUT_RDWR);
        return HTTPD_SOCK_ERR_FAIL;
    }
    return sent;
}

static esp_err_t ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        // Only WebSocket sockets use the short timeout; file transfers keep their defaults.
        int fd = httpd_req_to_sockfd(req);
        const struct timeval timeout = {.tv_sec = WEBIM_WS_IO_TIMEOUT_S};
        if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0 ||
                setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) {
            ESP_LOGW("http_webim", "WS timeout setup failed: errno=%d", errno);
            return ESP_FAIL;
        }
        return httpd_sess_set_send_override(req->handle, fd, ws_send);
    }
    httpd_ws_frame_t packet = {0};
    esp_err_t err = httpd_ws_recv_frame(req, &packet, 0);
    if (err != ESP_OK) {
        return err;
    }
    int fd = httpd_req_to_sockfd(req);
    if (packet.type == HTTPD_WS_TYPE_CLOSE) {
        http_server_webim_ws_fd_remove(fd);
        return ESP_OK;
    }
    if (packet.len > 512) {
        httpd_sess_trigger_close(req->handle, fd);
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *data = calloc(1, packet.len + 1);
    if (!data) {
        return ESP_ERR_NO_MEM;
    }
    packet.payload = data;
    err = httpd_ws_recv_frame(req, &packet, packet.len);
    cJSON *json = err == ESP_OK ? cJSON_Parse((char *)data) : NULL;
    free(data);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(json, "type"));
    const char *scope = cJSON_GetStringValue(cJSON_GetObjectItem(json, "scope"));
    bool subscribe = type && scope && strcmp(type, "subscribe") == 0 && strcmp(scope, "webim") == 0;
    claw_im_session_info_t *info = NULL;
    const char *session = cJSON_GetStringValue(cJSON_GetObjectItem(json, "session"));
    if (subscribe && session && session[0]) {
        info = calloc(1, sizeof(*info));
        err = info ? claw_im_catalog_get(http_server_runtime()->catalog, session, info) : ESP_ERR_NO_MEM;
        if (err != ESP_OK) {
            subscribe = false;
        }
    }
    cJSON_Delete(json);
    if (!subscribe) {
        free(info);
        return err;
    }
    http_server_ctx_t *ctx = http_server_ctx();
    bool registered = false;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    int available = -1;
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        if (ctx->webim_clients[i].fd == fd) {
            available = i;
            break;
        }
        if (ctx->webim_clients[i].fd < 0 && available < 0) {
            available = i;
        }
    }
    if (!registered && available >= 0) {
        if (ctx->webim_clients[available].fd != fd ||
                ctx->webim_clients[available].session_id != (info ? info->session_id : 0)) {
            ctx->webim_clients[available].generation = ++ctx->webim_generation;
        }
        ctx->webim_clients[available].fd = fd;
        ctx->webim_clients[available].session_id = info ? info->session_id : 0;
        strlcpy(ctx->webim_clients[available].session, info ? info->id : "", sizeof(ctx->webim_clients[available].session));
        registered = true;
    }
    xSemaphoreGive(ctx->webim_lock);
    if (!registered) {
        free(info);
        httpd_sess_trigger_close(req->handle, fd);
        return ESP_ERR_NO_MEM;
    }
    char response[128];
    snprintf(response, sizeof(response), "{\"type\":\"subscribed\",\"boot_id\":\"%s\",\"session\":\"%s\"}", ctx->boot_id, info ? info->id : "");
    free(info);
    packet = (httpd_ws_frame_t) {
        .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)response, .len = strlen(response)
    };
    return httpd_ws_send_frame(req, &packet);
}

esp_err_t http_server_register_webim_routes(httpd_handle_t server)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (!ctx->webim_lock) {
        ctx->webim_lock = xSemaphoreCreateMutex();
    }
    if (!ctx->webim_lock) {
        return ESP_ERR_NO_MEM;
    }
    ctx->webim_server = server;
    esp_err_t stream_err = http_server_webim_stream_start();
    if (stream_err != ESP_OK) {
        return stream_err;
    }
    for (size_t i = 0; i < WEBIM_WS_CLIENTS; i++) {
        ctx->webim_clients[i].fd = -1;
    }
    static const httpd_uri_t routes[] = {
        {.uri = "/api/webim/status", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/webim/send", .method = HTTP_POST, .handler = http_server_webim_send_session},
        {.uri = "/ws/webim", .method = HTTP_GET, .handler = ws_handler, .is_websocket = true},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        esp_err_t err = http_server_register_runtime_route(server, &routes[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
