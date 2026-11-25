/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_webim_stream.c"
#include <stdio.h>

static http_server_ctx_t context;
static bool mutex = true, queue_available = true;
static void (*queued)(void *);
static void *queued_ctx;
static size_t queued_count;
static agent_host_observer_cb_t callback;
static void *callback_ctx;
static cJSON *sent;
struct host_timer_t {
    esp_timer_create_args_t config;
};
http_server_ctx_t *http_server_ctx(void)
{
    return &context;
}

int xSemaphoreTake(SemaphoreHandle_t lock, unsigned wait)
{
    (void)wait;
    if (!*lock) {
        return 0;
    } *lock = false;
    return pdTRUE;
}

void xSemaphoreGive(SemaphoreHandle_t lock)
{
    assert(!*lock);
    *lock = true;
}

size_t strlcpy(char *out, const char *text, size_t size)
{
    size_t n = strlen(text);
    if (size) {
        size_t copy = n < size - 1 ? n : size - 1;
        memcpy(out, text, copy);
        out[copy] = 0;
    } return n;
}

int64_t esp_timer_get_time(void)
{
    return 100000;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *config, esp_timer_handle_t *out)
{
    *out = calloc(1, sizeof(**out));
    assert(*out);
    (*out)->config = *config;
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t delay)
{
    assert(timer && delay == STREAM_FLUSH_US);
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    assert(timer);
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    free(timer);
    return ESP_OK;
}

esp_err_t agent_host_add_observer(agent_host_handle_t agent, agent_host_observer_cb_t cb, void *ctx)
{
    assert(agent);
    callback = cb;
    callback_ctx = ctx;
    return ESP_OK;
}

esp_err_t agent_host_remove_observer(agent_host_handle_t agent, agent_host_observer_cb_t cb, void *ctx)
{
    assert(agent && cb == callback && ctx == callback_ctx);
    callback = NULL;
    return ESP_OK;
}

esp_err_t httpd_queue_work(httpd_handle_t server, void (*cb)(void *), void *arg)
{
    assert(server);
    if (!queue_available) {
        return ESP_FAIL;
    } assert(!queued);
    queued = cb;
    queued_ctx = arg;
    queued_count++;
    return ESP_OK;
}

int httpd_ws_get_fd_info(httpd_handle_t server, int fd)
{
    assert(server && fd > 0);
    return HTTPD_WS_CLIENT_WEBSOCKET;
}

esp_err_t httpd_ws_send_frame_async(httpd_handle_t server, int fd, httpd_ws_frame_t *frame)
{
    assert(server && frame->type == HTTPD_WS_TYPE_TEXT);
    cJSON *json = cJSON_ParseWithLength((char *)frame->payload, frame->len);
    assert(json);
    cJSON_AddNumberToObject(json, "fd", fd);
    cJSON_AddItemToArray(sent, json);
    return ESP_OK;
}

void http_server_webim_ws_fd_remove(int fd)
{
    (void)fd;
    assert(false);
}

void httpd_sess_trigger_close(httpd_handle_t server, int fd)
{
    (void)server;
    (void)fd;
    assert(false);
}

static void drain(void)
{
    assert(queued);
    void (*cb)(void *) = queued;
    queued = NULL;
    cb(queued_ctx);
}

static void clear_sent(void)
{
    cJSON_Delete(sent);
    sent = cJSON_CreateArray();
    assert(sent);
}

static void emit(int kind, const char *text)
{
    claw_agent_event_t event = {.kind = kind};
    if (kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA) {
        event.data.text_delta.text = (char *)text;
    }
    if (kind == CLAW_AGENT_EVENT_KIND_TOOL_CALL || kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED) {
        event.data.tool_call = (claw_agent_tool_call_event_t) {
            .id = "one", .name = "lua_exec", .arguments_json = "{}"
        };
        if (kind == CLAW_AGENT_EVENT_KIND_TOOL_CALL) {
            event.data.tool_result.ok = true;
            event.data.tool_result.summary = "result preview";
        }
    }
    const agent_host_event_t view = {.kind = AGENT_HOST_STREAM, .session_id = 7, .turn_id = 2, .event = &event};
    assert(!callback(&view, callback_ctx));
}

static const char *field(cJSON *item, const char *key)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(item, key));
    assert(text);
    return text;
}

int main(void)
{
    context.webim_lock = &mutex;
    context.webim_server = (void *)1;
    for (size_t i = 0; i < HTTP_WEBIM_WS_CLIENTS; i++) {
        context.webim_clients[i].fd = -1;
    }
    context.webim_clients[0].fd = 1; context.webim_clients[0].generation = 1; context.webim_clients[0].session_id = 7; strcpy(context.webim_clients[0].session, "a");
    context.webim_clients[1].fd = 2; context.webim_clients[1].generation = 2; context.webim_clients[1].session_id = 8; strcpy(context.webim_clients[1].session, "b");
    assert(http_server_webim_stream_start() == ESP_OK);
    assert(http_server_webim_stream_bind((agent_host_handle_t)1) == ESP_OK);
    clear_sent();
    char text[1801], joined[1801] = {0};
    for (size_t i = 0; i < 600; i++) {
        memcpy(text + i * 3, "中", 3);
    }
    text[1800] = 0;
    emit(CLAW_AGENT_EVENT_KIND_TURN_STARTED, NULL);
    emit(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, text);
    emit(CLAW_AGENT_EVENT_KIND_OUTPUT_END, NULL);
    emit(CLAW_AGENT_EVENT_KIND_TOOL_STARTED, NULL);
    emit(CLAW_AGENT_EVENT_KIND_TOOL_CALL, NULL);
    emit(CLAW_AGENT_EVENT_KIND_TURN_ENDED, NULL);
    tick(&context); tick(&context); assert(queued_count == 1); drain();
    cJSON *item;
    int stage = 0;
    cJSON_ArrayForEach(item, sent) {
        assert(cJSON_GetNumberValue(cJSON_GetObjectItem(item, "fd")) == 1);
        assert(strcmp(field(item, "session"), "a") == 0);
        const char *kind = field(item, "kind");
        if (strcmp(kind, "output.delta") == 0) {
            assert(strlen(field(item, "text")) % 3 == 0);
            strcat(joined, field(item, "text"));
        }
        if (strcmp(kind, "tool.started") == 0) {
            stage = 1;
        }
        if (strcmp(kind, "tool.finished") == 0) {
            assert(stage == 1);
            assert(cJSON_IsTrue(cJSON_GetObjectItem(item, "ok")));
            assert(strcmp(field(item, "result"), "result preview") == 0);
            stage = 2;
        }
    }
    assert(strcmp(text, joined) == 0 && stage == 2);
    // Events for a prior subscription cannot leak to a reused client slot.
    clear_sent(); emit(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "old"); context.webim_clients[0].generation++;
    emit(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "new"); tick(&context); drain();
    assert(cJSON_GetArraySize(sent) == 1 && strcmp(field(cJSON_GetArrayItem(sent, 0), "text"), "new") == 0);
    // Full queues and lock contention explicitly reset previews; producers never wait.
    clear_sent();
    for (size_t i = 0; i <= STREAM_QUEUE_ITEMS; i++) {
        emit(CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, NULL);
    }
    assert(atomic_load(&context.webim_stream_gap)); tick(&context); drain();
    assert(context.webim_stream->count == 0 && cJSON_GetArraySize(sent) == 2);
    assert(strcmp(field(cJSON_GetArrayItem(sent, 0), "type"), "stream.reset") == 0);
    clear_sent(); mutex = false; emit(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "lost"); mutex = true;
    queue_available = false; tick(&context); assert(!context.webim_stream->work_pending);
    queue_available = true; tick(&context); drain(); assert(cJSON_GetArraySize(sent) == 2);
    // Work that drains after stop observes the context, never a freed queue.
    emit(CLAW_AGENT_EVENT_KIND_TURN_ENDED, NULL); tick(&context);
    context.webim_server = NULL;
    http_server_webim_stream_delete(); drain();
    assert(!context.webim_stream);
    // A runtime already draining may still invoke its registered callback.
    emit(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "after HTTP stop");
    cJSON_Delete(sent);
    printf("PASS: UTF-8 batching, event order, subscription isolation, overflow, contention and stop; queue allocation=%zu bytes\n", sizeof(struct http_webim_stream_t));
}
