/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_webim_stream_test.c"
#include <stdio.h>

#include "unity.h"

static http_server_ctx_t s_context;
static bool s_mutex = true;
static bool s_queue_available = true;
static void (*s_queued)(void *);
static void *s_queued_ctx;
static size_t s_queued_count;
static agent_host_observer_cb_t s_callback;
static void *s_callback_ctx;
static cJSON *s_sent;
static int64_t s_now_us;
static int64_t s_send_delay_us;
static int s_failed_fd;
static int s_closed_fd;

struct host_timer_t {
    esp_timer_create_args_t config;
};

static http_server_ctx_t *http_server_ctx(void)
{
    return &s_context;
}

static int xSemaphoreTake(SemaphoreHandle_t lock, unsigned wait)
{
    (void)wait;
    if (!*lock) {
        return 0;
    }
    *lock = false;
    return pdTRUE;
}

static void xSemaphoreGive(SemaphoreHandle_t lock)
{
    assert(!*lock);
    *lock = true;
}

static int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

static esp_err_t esp_timer_create(const esp_timer_create_args_t *config, esp_timer_handle_t *out)
{
    *out = calloc(1, sizeof(**out));
    assert(*out);
    (*out)->config = *config;
    return ESP_OK;
}

static esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t delay)
{
    assert(timer && delay == STREAM_FLUSH_US);
    return ESP_OK;
}

static esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    assert(timer);
    return ESP_OK;
}

static esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    free(timer);
    return ESP_OK;
}

esp_err_t agent_host_add_observer(agent_host_handle_t agent, agent_host_observer_cb_t cb, void *ctx)
{
    assert(agent);
    s_callback = cb;
    s_callback_ctx = ctx;
    return ESP_OK;
}

esp_err_t agent_host_remove_observer(agent_host_handle_t agent, agent_host_observer_cb_t cb, void *ctx)
{
    assert(agent && cb == s_callback && ctx == s_callback_ctx);
    s_callback = NULL;
    return ESP_OK;
}

static esp_err_t httpd_queue_work(httpd_handle_t server, void (*cb)(void *), void *arg)
{
    assert(server);
    if (!s_queue_available) {
        return ESP_FAIL;
    }
    assert(!s_queued);
    s_queued = cb;
    s_queued_ctx = arg;
    s_queued_count++;
    return ESP_OK;
}

static int httpd_ws_get_fd_info(httpd_handle_t server, int fd)
{
    assert(server && fd > 0);
    return HTTPD_WS_CLIENT_WEBSOCKET;
}

static esp_err_t httpd_ws_send_frame_async(httpd_handle_t server, int fd, httpd_ws_frame_t *frame)
{
    assert(server && frame->type == HTTPD_WS_TYPE_TEXT);
    s_now_us += s_send_delay_us;
    if (fd == s_failed_fd) {
        return ESP_FAIL;
    }
    cJSON *json = cJSON_ParseWithLength((char *)frame->payload, frame->len);
    assert(json);
    cJSON_AddNumberToObject(json, "fd", fd);
    cJSON_AddItemToArray(s_sent, json);
    return ESP_OK;
}

static void http_server_webim_ws_fd_remove(int fd)
{
    for (size_t index = 0; index < HTTP_WEBIM_WS_CLIENTS; index++) {
        if (s_context.webim_clients[index].fd == fd) {
            s_context.webim_clients[index].fd = -1;
        }
    }
}

static void httpd_sess_trigger_close(httpd_handle_t server, int fd)
{
    assert(server);
    s_closed_fd = fd;
}

static void drain_work(void)
{
    TEST_ASSERT_NOT_NULL(s_queued);
    void (*cb)(void *) = s_queued;
    s_queued = NULL;
    cb(s_queued_ctx);
}

static void clear_sent(void)
{
    cJSON_Delete(s_sent);
    s_sent = cJSON_CreateArray();
    TEST_ASSERT_NOT_NULL(s_sent);
}

static void emit_event(int kind, const char *text)
{
    claw_agent_event_t event = {.kind = kind};
    if (kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA) {
        event.data.text_delta.text = (char *)text;
    }
    if (kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED) {
        event.data.tool_call = (claw_agent_tool_call_event_t) {
            .id = "one", .name = "lua_exec", .arguments_json = "{}"
        };
    } else if (kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT) {
        event.data.tool_result = (claw_agent_tool_result_event_t) {
            .call = {.id = "one", .name = "lua_exec", .arguments_json = "{}"},
            .ok = true,
            .summary = "result preview",
        };
    }
    const agent_host_event_t view = {.kind = AGENT_HOST_STREAM, .session_id = 7, .turn_id = 2, .event = &event};
    TEST_ASSERT_EQUAL(0, s_callback(&view, s_callback_ctx));
}

static const char *json_field(cJSON *item, const char *key)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(item, key));
    TEST_ASSERT_NOT_NULL(text);
    return text;
}

TEST_CASE("http_server webim stream enforces UTF-8 batching, order, isolation, overflow, contention and stop", "[http_server]")
{
    memset(&s_context, 0, sizeof(s_context));
    s_mutex = true;
    s_queue_available = true;
    s_queued = NULL;
    s_queued_ctx = NULL;
    s_queued_count = 0;
    s_callback = NULL;
    s_callback_ctx = NULL;
    s_sent = NULL;
    s_now_us = 100000;
    s_send_delay_us = 0;
    s_failed_fd = -1;
    s_closed_fd = -1;

    s_context.webim_lock = &s_mutex;
    s_context.webim_server = (void *)1;
    for (size_t i = 0; i < HTTP_WEBIM_WS_CLIENTS; i++) {
        s_context.webim_clients[i].fd = -1;
    }
    s_context.webim_clients[0].fd = 1;
    s_context.webim_clients[0].generation = 1;
    s_context.webim_clients[0].session_id = 7;
    strcpy(s_context.webim_clients[0].session, "a");
    s_context.webim_clients[1].fd = 2;
    s_context.webim_clients[1].generation = 2;
    s_context.webim_clients[1].session_id = 8;
    strcpy(s_context.webim_clients[1].session, "b");

    TEST_ASSERT_EQUAL(ESP_OK, http_server_webim_stream_start());
    TEST_ASSERT_EQUAL(ESP_OK, http_server_webim_stream_bind((agent_host_handle_t)1));
    clear_sent();

    char text[1801];
    char joined[1801] = {0};
    for (size_t i = 0; i < 600; i++) {
        memcpy(text + i * 3, "中", 3);
    }
    text[1800] = '\0';

    emit_event(CLAW_AGENT_EVENT_KIND_TURN_STARTED, NULL);
    emit_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, text);
    emit_event(CLAW_AGENT_EVENT_KIND_OUTPUT_END, NULL);
    emit_event(CLAW_AGENT_EVENT_KIND_TOOL_STARTED, NULL);
    emit_event(CLAW_AGENT_EVENT_KIND_TOOL_RESULT, NULL);
    emit_event(CLAW_AGENT_EVENT_KIND_TURN_ENDED, NULL);
    tick(&s_context);
    tick(&s_context);
    TEST_ASSERT_EQUAL_UINT(1U, (unsigned)s_queued_count);
    drain_work();
    TEST_ASSERT_EQUAL(STREAM_BATCH_ITEMS, cJSON_GetArraySize(s_sent));
    TEST_ASSERT_GREATER_THAN(0, s_context.webim_stream->count);
    while (s_context.webim_stream->count) {
        tick(&s_context);
        drain_work();
    }

    cJSON *item = NULL;
    int stage = 0;
    cJSON_ArrayForEach(item, s_sent) {
        TEST_ASSERT_EQUAL_DOUBLE(1.0, cJSON_GetNumberValue(cJSON_GetObjectItem(item, "fd")));
        TEST_ASSERT_EQUAL_STRING("a", json_field(item, "session"));
        TEST_ASSERT_EQUAL_DOUBLE(7.0, cJSON_GetNumberValue(cJSON_GetObjectItem(item, "session_id")));
        const char *kind = json_field(item, "kind");
        if (strcmp(kind, "output.delta") == 0) {
            TEST_ASSERT_EQUAL_UINT(0U, (unsigned)(strlen(json_field(item, "text")) % 3));
            strcat(joined, json_field(item, "text"));
        }
        if (strcmp(kind, "tool.started") == 0) {
            stage = 1;
        }
        if (strcmp(kind, "tool.finished") == 0) {
            TEST_ASSERT_EQUAL(1, stage);
            TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(item, "ok")));
            TEST_ASSERT_EQUAL_STRING("result preview", json_field(item, "result"));
            stage = 2;
        }
    }
    TEST_ASSERT_EQUAL_STRING(text, joined);
    TEST_ASSERT_EQUAL(2, stage);

    // Events for a prior subscription cannot leak to a reused client slot.
    clear_sent();
    emit_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "old");
    s_context.webim_clients[0].generation++;
    emit_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "new");
    tick(&s_context);
    drain_work();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(s_sent));
    TEST_ASSERT_EQUAL_STRING("new", json_field(cJSON_GetArrayItem(s_sent, 0), "text"));

    // Full queues and lock contention explicitly reset previews; producers never wait.
    clear_sent();
    for (size_t i = 0; i <= STREAM_QUEUE_ITEMS; i++) {
        emit_event(CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, NULL);
    }
    TEST_ASSERT_TRUE(atomic_load(&s_context.webim_stream_gap));
    tick(&s_context);
    drain_work();
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)s_context.webim_stream->count);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(s_sent));
    TEST_ASSERT_EQUAL_STRING("stream.reset", json_field(cJSON_GetArrayItem(s_sent, 0), "type"));

    clear_sent();
    s_mutex = false;
    emit_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "lost");
    s_mutex = true;
    s_queue_available = false;
    tick(&s_context);
    TEST_ASSERT_FALSE(s_context.webim_stream->work_pending);
    s_queue_available = true;
    tick(&s_context);
    drain_work();
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(s_sent));

    // Slow sends yield between events without losing the remaining queue.
    clear_sent();
    s_send_delay_us = STREAM_BATCH_BUDGET_US;
    emit_event(CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, NULL);
    emit_event(CLAW_AGENT_EVENT_KIND_TURN_ENDED, NULL);
    tick(&s_context);
    drain_work();
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(s_sent));
    TEST_ASSERT_EQUAL_UINT(1, s_context.webim_stream->count);
    TEST_ASSERT_FALSE(s_context.webim_stream->work_pending);
    s_send_delay_us = 0;
    tick(&s_context);
    drain_work();
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(s_sent));

    // A failed subscriber is closed while healthy subscribers still receive the event.
    clear_sent();
    s_context.webim_clients[1].session_id = 7;
    s_failed_fd = 1;
    emit_event(CLAW_AGENT_EVENT_KIND_TURN_ENDED, NULL);
    tick(&s_context);
    drain_work();
    TEST_ASSERT_EQUAL(1, s_closed_fd);
    TEST_ASSERT_EQUAL(-1, s_context.webim_clients[0].fd);
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(s_sent));
    TEST_ASSERT_EQUAL_DOUBLE(2, cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetArrayItem(s_sent, 0), "fd")));

    // Work that drains after stop observes the context, never a freed queue.
    emit_event(CLAW_AGENT_EVENT_KIND_TURN_ENDED, NULL);
    tick(&s_context);
    s_context.webim_server = NULL;
    http_server_webim_stream_delete();
    drain_work();
    TEST_ASSERT_NULL(s_context.webim_stream);

    // A runtime already draining may still invoke its registered callback.
    emit_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, "after HTTP stop");
    cJSON_Delete(s_sent);
    s_sent = NULL;
}
