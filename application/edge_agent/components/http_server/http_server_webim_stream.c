/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Transient Agent activity, owned by the HTTP server. No transcript/storage writes.
#include "http_server_priv.h"
#include "agent_host.h"
#include "esp_timer.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define STREAM_QUEUE_ITEMS 16
#define STREAM_TEXT_BYTES 768
#define STREAM_FLUSH_US 50000
#define STREAM_BATCH_ITEMS 4
#define STREAM_BATCH_BUDGET_US 50000

typedef struct {
    uint32_t session_id, turn_id, iteration_id, source_turn_id;
    uint32_t generations[HTTP_WEBIM_WS_CLIENTS];
    claw_agent_event_kind_t kind;
    int64_t timestamp_ms;
    bool ok, background, background_turn;
    union {
        char text[STREAM_TEXT_BYTES];
        struct {
            char id[96], name[64], arguments[384], result[CLAW_AGENT_TOOL_RESULT_PREVIEW_BYTES + 1];
        } tool;
    } data;
} stream_packet_t;

struct http_webim_stream_t {
    esp_timer_handle_t timer;
    stream_packet_t queue[STREAM_QUEUE_ITEMS];
    stream_packet_t sending; // HTTP task scratch, kept off its stack.
    size_t head, count;
    bool work_pending;
};

static size_t utf8_prefix(const char *text, size_t limit)
{
    size_t size = strnlen(text, limit + 1);
    if (size <= limit) {
        return size;
    }
    size = limit;
    while (size && ((unsigned char)text[size] & 0xc0) == 0x80) {
        size--;
    }
    return size;
}

static void copy_preview(char *out, size_t size, const char *text)
{
    if (!text) {
        text = "";
    }
    size_t n = utf8_prefix(text, size - 1);
    memcpy(out, text, n);
    out[n] = 0;
}

// agent_host synchronizes observer removal against this callback. Never wait for
// the HTTP task or a socket here; overflow explicitly invalidates live previews.
static bool observe(const agent_host_event_t *view, void *arg)
{
    http_server_ctx_t *ctx = arg;
    if (view->kind != AGENT_HOST_STREAM || !view->event) {
        return false;
    }
    const claw_agent_event_t *event = view->event;
    switch (event->kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED:
    case CLAW_AGENT_EVENT_KIND_ITERATION_STARTED:
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
    case CLAW_AGENT_EVENT_KIND_TOOL_STARTED:
    case CLAW_AGENT_EVENT_KIND_TOOL_RESULT:
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
    case CLAW_AGENT_EVENT_KIND_ERROR:
    case CLAW_AGENT_EVENT_KIND_CLOSED:
    case CLAW_AGENT_EVENT_KIND_CANCELLED:
    case CLAW_AGENT_EVENT_KIND_INTERRUPTED:
        break;
    default: return false;
    }
    if (xSemaphoreTake(ctx->webim_lock, 0) != pdTRUE) {
        atomic_store(&ctx->webim_stream_gap, true);
        return false;
    }
    struct http_webim_stream_t *stream = ctx->webim_stream;
    if (!stream) {
        xSemaphoreGive(ctx->webim_lock);
        return false;
    }
    bool watched = false;
    for (size_t i = 0; ctx->webim_server && i < HTTP_WEBIM_WS_CLIENTS; i++) {
        watched |= ctx->webim_clients[i].fd >= 0 && ctx->webim_clients[i].session_id == view->session_id;
    }
    if (!watched) {
        xSemaphoreGive(ctx->webim_lock);
        return false;
    }
    const char *text = event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA ? event->data.text_delta.text : "";
    if (!text) {
        text = "";
    }
    do {
        stream_packet_t *packet = NULL;
        if (event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA && stream->count) {
            stream_packet_t *tail = &stream->queue[(stream->head + stream->count - 1) % STREAM_QUEUE_ITEMS];
            bool same = tail->kind == event->kind && tail->session_id == view->session_id && tail->turn_id == view->turn_id;
            for (size_t i = 0; same && i < HTTP_WEBIM_WS_CLIENTS; i++) {
                same = tail->generations[i] == ctx->webim_clients[i].generation;
            }
            if (same && strlen(tail->data.text) < STREAM_TEXT_BYTES - 4) {
                packet = tail;
            }
        }
        if (!packet) {
            if (stream->count == STREAM_QUEUE_ITEMS) {
                atomic_store(&ctx->webim_stream_gap, true);
                break;
            }
            packet = &stream->queue[(stream->head + stream->count++) % STREAM_QUEUE_ITEMS];
            memset(packet, 0, sizeof(*packet));
            packet->kind = event->kind;
            packet->session_id = view->session_id;
            packet->turn_id = view->turn_id;
            packet->timestamp_ms = esp_timer_get_time() / 1000;
            for (size_t i = 0; i < HTTP_WEBIM_WS_CLIENTS; i++) {
                packet->generations[i] = ctx->webim_clients[i].generation;
            }
        }
        if (event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA) {
            size_t used = strlen(packet->data.text);
            size_t n = utf8_prefix(text, sizeof(packet->data.text) - used - 1);
            memcpy(packet->data.text + used, text, n);
            packet->data.text[used + n] = 0;
            text += n;
        } else if (event->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED || event->kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT) {
            const claw_agent_tool_call_event_t *call = event->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED ?
                                                       &event->data.tool_call : &event->data.tool_result.call;
            copy_preview(packet->data.tool.id, sizeof(packet->data.tool.id), call->id);
            copy_preview(packet->data.tool.name, sizeof(packet->data.tool.name), call->name);
            copy_preview(packet->data.tool.arguments, sizeof(packet->data.tool.arguments), call->arguments_json);
            if (event->kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT) {
                packet->ok = event->data.tool_result.ok;
                packet->background = event->data.tool_result.background;
                copy_preview(packet->data.tool.result, sizeof(packet->data.tool.result), event->data.tool_result.summary);
            }
        } else if (event->kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED) {
            packet->source_turn_id = event->data.turn_started.source_turn_id;
            packet->background_turn = event->data.turn_started.origin == CLAW_AGENT_TURN_ORIGIN_TOOL_CALL;
        } else if (event->kind == CLAW_AGENT_EVENT_KIND_ERROR) {
            copy_preview(packet->data.text, sizeof(packet->data.text), event->data.error.message);
        } else if (event->kind == CLAW_AGENT_EVENT_KIND_ITERATION_STARTED) {
            packet->iteration_id = event->data.iteration.iteration_id;
        }
    } while (*text);
    xSemaphoreGive(ctx->webim_lock);
    return false;
}

static const char *kind_name(claw_agent_event_kind_t kind)
{
    switch (kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED: return "turn.started";
    case CLAW_AGENT_EVENT_KIND_ITERATION_STARTED: return "iteration.started";
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA: return "output.delta";
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END: return "output.end";
    case CLAW_AGENT_EVENT_KIND_TOOL_STARTED: return "tool.started";
    case CLAW_AGENT_EVENT_KIND_TOOL_RESULT: return "tool.finished";
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED: return "input.requested";
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED: return "turn.ended";
    case CLAW_AGENT_EVENT_KIND_ERROR: return "error";
    case CLAW_AGENT_EVENT_KIND_CANCELLED: return "turn.cancelled";
    case CLAW_AGENT_EVENT_KIND_INTERRUPTED: return "turn.interrupted";
    default: return "closed";
    }
}

// Runs only on the HTTP task. Socket backpressure cannot park the Agent worker.
static void flush(void *arg)
{
    http_server_ctx_t *ctx = arg;
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    struct http_webim_stream_t *stream = ctx->webim_stream;
    if (!ctx->webim_server || !stream) {
        xSemaphoreGive(ctx->webim_lock);
        return;
    }
    httpd_handle_t server = ctx->webim_server;
    bool gap = atomic_exchange(&ctx->webim_stream_gap, false);
    if (gap) {
        stream->head = stream->count = 0;
    }
    // Bound each HTTP work item so ordinary requests still get a turn.
    size_t remaining = stream->count < STREAM_BATCH_ITEMS ? stream->count : STREAM_BATCH_ITEMS;
    xSemaphoreGive(ctx->webim_lock);
    int64_t started = esp_timer_get_time();
    while (gap || remaining > 0) {
        if (!gap) {
            remaining--;
        }
        xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
        if (!ctx->webim_server) {
            xSemaphoreGive(ctx->webim_lock);
            break;
        }
        stream_packet_t *packet = &stream->sending;
        if (!gap) {
            *packet = stream->queue[stream->head];
            stream->head = (stream->head + 1) % STREAM_QUEUE_ITEMS;
            stream->count--;
        }
        xSemaphoreGive(ctx->webim_lock);
        for (size_t i = 0; i < HTTP_WEBIM_WS_CLIENTS; i++) {
            char session[33];
            xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
            int fd = ctx->webim_clients[i].fd;
            bool valid = ctx->webim_server == server && fd >= 0 && ctx->webim_clients[i].session_id &&
                         (gap || (ctx->webim_clients[i].session_id == packet->session_id &&
                                  ctx->webim_clients[i].generation == packet->generations[i]));
            strlcpy(session, ctx->webim_clients[i].session, sizeof(session));
            xSemaphoreGive(ctx->webim_lock);
            if (!valid) {
                continue;
            }
            cJSON *json = cJSON_CreateObject();
            if (!json) {
                atomic_store(&ctx->webim_stream_gap, true);
                break;
            }
            bool ok = cJSON_AddStringToObject(json, "type", gap ? "stream.reset" : "agent.event") &&
                      cJSON_AddStringToObject(json, "session", session);
            if (!gap) {
                ok = ok && cJSON_AddStringToObject(json, "kind", kind_name(packet->kind)) &&
                     cJSON_AddNumberToObject(json, "session_id", packet->session_id) &&
                     cJSON_AddNumberToObject(json, "turn_id", packet->turn_id) &&
                     cJSON_AddNumberToObject(json, "timestamp_ms", (double)packet->timestamp_ms) &&
                     cJSON_AddNumberToObject(json, "iteration_id", packet->iteration_id);
                if (packet->kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED) {
                    ok = ok && cJSON_AddNumberToObject(json, "source_turn_id", packet->source_turn_id) &&
                         cJSON_AddStringToObject(json, "origin", packet->background_turn ? "tool_call" : "user");
                }
                if (packet->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA || packet->kind == CLAW_AGENT_EVENT_KIND_ERROR) {
                    ok = ok && cJSON_AddStringToObject(json, "text", packet->data.text);
                }
                if (packet->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED || packet->kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT) {
                    ok = ok && cJSON_AddStringToObject(json, "tool_call_id", packet->data.tool.id) &&
                         cJSON_AddStringToObject(json, "tool_name", packet->data.tool.name) &&
                         cJSON_AddStringToObject(json, "arguments", packet->data.tool.arguments) &&
                         cJSON_AddStringToObject(json, "result", packet->data.tool.result) &&
                         cJSON_AddBoolToObject(json, "ok", packet->ok) && cJSON_AddBoolToObject(json, "background", packet->background);
                }
            }
            char *text = ok ? cJSON_PrintUnformatted(json) : NULL;
            cJSON_Delete(json);
            if (!text) {
                atomic_store(&ctx->webim_stream_gap, true);
                break;
            }
            httpd_ws_frame_t frame = {.type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)text, .len = strlen(text)};
            if (httpd_ws_get_fd_info(server, fd) != HTTPD_WS_CLIENT_WEBSOCKET ||
                    httpd_ws_send_frame_async(server, fd, &frame) != ESP_OK) {
                http_server_webim_ws_fd_remove(fd);
                httpd_sess_trigger_close(server, fd);
            }
            free(text);
        }
        gap = false;
        // Finish delivery to this event's subscribers, then yield to HTTP requests.
        if (esp_timer_get_time() - started >= STREAM_BATCH_BUDGET_US) {
            break;
        }
    }
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    stream->work_pending = false;
    xSemaphoreGive(ctx->webim_lock);
}

static void tick(void *arg)
{
    http_server_ctx_t *ctx = arg;
    if (xSemaphoreTake(ctx->webim_lock, 0) != pdTRUE) {
        return;
    }
    struct http_webim_stream_t *stream = ctx->webim_stream;
    httpd_handle_t server = ctx->webim_server;
    bool queue = server && stream && !stream->work_pending && (stream->count || atomic_load(&ctx->webim_stream_gap));
    if (queue) {
        stream->work_pending = true;
    }
    if (queue && httpd_queue_work(server, flush, ctx) != ESP_OK) {
        stream->work_pending = false;
    }
    xSemaphoreGive(ctx->webim_lock);
}

esp_err_t http_server_webim_stream_start(void)
{
    http_server_ctx_t *ctx = http_server_ctx();
    if (ctx->webim_stream) {
        return ESP_OK;
    }
    struct http_webim_stream_t *stream = calloc(1, sizeof(*stream));
    if (!stream) {
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&ctx->webim_stream_gap, false);
    const esp_timer_create_args_t config = {.callback = tick, .arg = ctx, .name = "webim_stream", .skip_unhandled_events = true};
    esp_err_t err = esp_timer_create(&config, &stream->timer);
    if (err != ESP_OK) {
        free(stream);
        return err;
    }
    ctx->webim_stream = stream;
    err = esp_timer_start_periodic(stream->timer, STREAM_FLUSH_US);
    if (err != ESP_OK) {
        ctx->webim_stream = NULL;
        esp_timer_delete(stream->timer);
        free(stream);
    }
    return err;
}

esp_err_t http_server_webim_stream_bind(agent_host_handle_t agent)
{
    return agent_host_add_observer(agent, observe, http_server_ctx());
}

void http_server_webim_stream_unbind(agent_host_handle_t agent)
{
    (void)agent_host_remove_observer(agent, observe, http_server_ctx());
}

// Called after stopping HTTP and detaching the app callback. Pending HTTP work
// has drained; timer callbacks touch only the context under webim_lock.
void http_server_webim_stream_delete(void)
{
    http_server_ctx_t *ctx = http_server_ctx();
    struct http_webim_stream_t *stream = ctx->webim_stream;
    if (!stream) {
        return;
    }
    esp_timer_stop(stream->timer);
    esp_timer_delete(stream->timer);
    xSemaphoreTake(ctx->webim_lock, portMAX_DELAY);
    ctx->webim_stream = NULL;
    xSemaphoreGive(ctx->webim_lock);
    free(stream);
}
