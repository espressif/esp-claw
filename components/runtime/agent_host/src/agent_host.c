/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded session ownership, input-route FIFO and fair nonblocking stream polling.
#include "agent_host.h"
#include <stdatomic.h>
#include <stdio.h>
#include <inttypes.h>
#include "esp_random.h"
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/semphr.h"

#define STREAM_EVENTS_PER_PASS 8
#define STREAM_POLL_MS 10
#define SERVICE_STACK_BYTES 8192
#define PRINCIPAL_BYTES 96
#define APPROVAL_CODE_MIN 1000
#define APPROVAL_CODE_COUNT 9000
#define ROUTE_HISTORY_ITEMS 128
#define ROUTE_WAIT_ITEMS 32
#define ROUTE_WAIT_MS 2000

typedef struct pending_t {
    agent_host_reply_route_t route;
    char sender[PRINCIPAL_BYTES];
    struct pending_t *next;
} pending_t;
typedef struct {
    uint32_t id, turn_id, request_id, last_turn_id;
    bool open, closing, deleted, publishing_request, receive_failed;
    bool restricted, active_route_valid, operation_pending;
    agent_host_operation_t *operation;
    bool turn_did_work;
    agent_host_turn_result_t turn_failure;
    claw_execution_source_t owner_source;
    uint64_t owner_session;
    char principal[PRINCIPAL_BYTES];
    agent_host_reply_route_t active;
    char sender[PRINCIPAL_BYTES];
    pending_t *head, *tail;
    size_t pending_count;
    uint64_t input_operation;
    uint32_t input_request;
    pending_t *input_route;
    agent_host_input_control_t input_control;
    char *output;
    size_t output_length, output_capacity;
    bool discarded, suppressed, output_pending;
    int64_t output_retry_us;
} session_t;
typedef struct {
    uint32_t session_id, turn_id;
    agent_host_reply_route_t route;
} route_history_t;
typedef struct route_wait_t {
    uint32_t session_id, turn_id;
    int64_t deadline_us;
    claw_agent_route_cb_t callback;
    void *ctx;
    esp_err_t result;
    agent_host_reply_route_t route;
    struct route_wait_t *next;
} route_wait_t;
typedef struct {
    agent_host_observer_cb_t cb;
    void *ctx;
} observer_t;
struct agent_host_t {
    agent_host_config_t config;
    SemaphoreHandle_t mutex, wake;
    SemaphoreHandle_t observer_lock; // Held while observers run, so removal waits.
    observer_t observers[AGENT_HOST_MAX_OBSERVERS]; // Compacted in registration order.
    session_t **sessions;
    route_history_t *routes;
    size_t route_next, route_wait_count;
    route_wait_t *route_waits;
    agent_host_turn_result_t last_result;
    uint32_t completion_seq;
    int64_t completed_at_us;
    bool stopping; // Protected by mutex; lifecycle methods serialized by host.
    atomic_bool running;
};
// SDK-style callbacks are synchronous; this only guards self-joining lifecycle calls.
static _Thread_local agent_host_handle_t callback_service;
static const char *TAG = "agent_service";

static void lock(agent_host_handle_t h)
{
    xSemaphoreTake(h->mutex, portMAX_DELAY);
}

static void unlock(agent_host_handle_t h)
{
    xSemaphoreGive(h->mutex);
}

static agent_host_activity_t activity_locked(agent_host_handle_t h, size_t active_subagents)
{
    agent_host_activity_t activity = {
        .active_subagents = active_subagents,
        .last_result = h->last_result,
        .completion_seq = h->completion_seq,
        .completed_at_us = h->completed_at_us,
    };
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        const session_t *session = h->sessions[i];
        if (!session) {
            continue;
        }
        bool waiting = session->request_id && !session->closing;
        if (session->turn_id || waiting) {
            ++activity.active_turns;
            activity.waiting_turns += waiting;
        }
    }
    return activity;
}

esp_err_t agent_host_try_get_activity(agent_host_handle_t h, agent_host_activity_t *out)
{
    if (!h || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t active_subagents = 0;
    esp_err_t err = claw_agent_try_get_active_subagents(&active_subagents);
    if (err != ESP_OK) {
        return err;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_NOT_FINISHED;
    }
    err = h->stopping ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        *out = activity_locked(h, active_subagents);
    }
    unlock(h);
    return err;
}

// Called after clearing the retiring turn ID while still under the host lock.
static void finish_activity_locked(agent_host_handle_t h, const session_t *session, size_t active_subagents)
{
    agent_host_turn_result_t result = session->turn_failure;
    if (result == AGENT_HOST_TURN_NONE) {
        if (session->closing || h->stopping) {
            result = AGENT_HOST_TURN_CANCELLED;
        } else if (session->turn_did_work) {
            result = AGENT_HOST_TURN_SUCCEEDED;
        }
    }
    agent_host_activity_t snapshot = activity_locked(h, active_subagents);
    if (result != AGENT_HOST_TURN_NONE && snapshot.active_turns == 0 && snapshot.active_subagents == 0) {
        h->last_result = result;
        ++h->completion_seq;
        h->completed_at_us = esp_timer_get_time();
    }
}

static bool restricted(const claw_execution_context_t *ctx)
{
    return ctx->source == CLAW_EXECUTION_MODEL || ctx->source == CLAW_EXECUTION_MCP;
}

static bool valid_context(const claw_execution_context_t *ctx)
{
    return ctx && ctx->source >= CLAW_EXECUTION_MODEL && ctx->source <= CLAW_EXECUTION_MCP && ctx->principal &&
           ctx->principal[0] && strlen(ctx->principal) < PRINCIPAL_BYTES;
}

static bool owns(const session_t *s, const claw_execution_context_t *ctx)
{
    return !restricted(ctx) || (s && s->restricted && s->owner_source == ctx->source &&
                                s->owner_session == ctx->session_id && !strcmp(s->principal, ctx->principal));
}

static esp_err_t authorize(const session_t *s, const claw_execution_context_t *ctx, uint32_t id)
{
    if (!valid_context(ctx) || !id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!owns(s, ctx) || (ctx->source == CLAW_EXECUTION_MODEL && ctx->session_id == id)) {
        return ESP_ERR_NOT_ALLOWED;
    }
    return ESP_OK;
}

static session_t *find(agent_host_handle_t h, uint32_t id)
{
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        if (h->sessions[i] && h->sessions[i]->id == id) {
            return h->sessions[i];
        }
    }
    return NULL;
}

static esp_err_t route_locked(agent_host_handle_t h, uint32_t id, uint32_t turn, agent_host_reply_route_t *out)
{
    session_t *s = find(h, id);
    if (!s || !s->open || s->closing || s->deleted || h->stopping) {
        return ESP_ERR_NOT_FOUND;
    }
    if (s->turn_id == turn) {
        if (!s->active_route_valid) {
            return ESP_ERR_NOT_FOUND;
        }
        *out = s->active;
        return ESP_OK;
    }
    for (size_t i = 0; i < ROUTE_HISTORY_ITEMS; i++) {
        if (h->routes[i].session_id == id && h->routes[i].turn_id == turn) {
            *out = h->routes[i].route;
            return ESP_OK;
        }
    }
    return turn > s->last_turn_id ? ESP_ERR_NOT_FINISHED : ESP_ERR_NOT_FOUND;
}

static void remember_route(agent_host_handle_t h, const session_t *s)
{
    if (!s->active_route_valid) {
        return;
    }
    route_history_t *entry = &h->routes[h->route_next];
    entry->session_id = s->id;
    entry->turn_id = s->turn_id;
    entry->route = s->active;
    h->route_next = (h->route_next + 1) % ROUTE_HISTORY_ITEMS;
}

static void route_notify(agent_host_handle_t h, route_wait_t *wait)
{
    agent_host_handle_t previous = callback_service;
    callback_service = h;
    wait->callback(wait->result, wait->result == ESP_OK ? &wait->route : NULL, wait->ctx);
    callback_service = previous;
    free(wait);
}

// Called locked; detach completed waiters before invoking callbacks outside the lock.
static void resolve_waiters(agent_host_handle_t h)
{
    route_wait_t *ready = NULL, **link = &h->route_waits;
    while (*link) {
        route_wait_t *wait = *link;
        wait->result = route_locked(h, wait->session_id, wait->turn_id, &wait->route);
        if (wait->result == ESP_ERR_NOT_FINISHED && esp_timer_get_time() < wait->deadline_us) {
            link = &wait->next;
            continue;
        }
        if (wait->result == ESP_ERR_NOT_FINISHED) {
            wait->result = ESP_ERR_TIMEOUT;
        }
        *link = wait->next;
        wait->next = ready;
        ready = wait;
        h->route_wait_count--;
    }
    unlock(h);
    while (ready) {
        route_wait_t *wait = ready;
        ready = wait->next;
        route_notify(h, wait);
    }
    lock(h);
}

static session_t *allocate_session(agent_host_handle_t h, const claw_execution_context_t *ctx)
{
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        if (h->sessions[i]) {
            continue;
        }
        session_t *s = calloc(1, sizeof(*s));
        if (!s) {
            return NULL;
        }
        s->restricted = restricted(ctx);
        s->owner_source = ctx->source;
        s->owner_session = ctx->session_id;
        strcpy(s->principal, ctx->principal);
        h->sessions[i] = s;
        return s;
    }
    return NULL;
}

static void clear_pending(session_t *s)
{
    while (s->head) {
        pending_t *p = s->head;
        s->head = p->next;
        free(p);
    }
    s->tail = NULL;
    s->pending_count = 0;
}

static void forget_routes(agent_host_handle_t h, uint32_t id)
{
    for (size_t i = 0; i < ROUTE_HISTORY_ITEMS; i++) {
        if (h->routes[i].session_id == id) {
            memset(&h->routes[i], 0, sizeof(h->routes[i]));
        }
    }
}

static void remove_session(agent_host_handle_t h, session_t *s)
{
    forget_routes(h, s->id);
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        if (h->sessions[i] == s) {
            h->sessions[i] = NULL;
        }
    }
    clear_pending(s);
    free(s->output);
    free(s->operation);
    s->operation = NULL;
    free(s);
}

static esp_err_t notify(agent_host_handle_t h, const agent_host_event_t *event, bool observe)
{
    agent_host_handle_t previous = callback_service;
    callback_service = h;
    bool claimed = false;
    if (observe) {
        xSemaphoreTake(h->observer_lock, portMAX_DELAY);
        for (size_t i = 0; !claimed && i < AGENT_HOST_MAX_OBSERVERS && h->observers[i].cb; ++i) {
            claimed = h->observers[i].cb(event, h->observers[i].ctx);
        }
        xSemaphoreGive(h->observer_lock);
    }
    esp_err_t err = claimed || !h->config.on_event ? ESP_OK : h->config.on_event(event, h->config.user_ctx);
    callback_service = previous;
    if (err != ESP_OK && err != ESP_ERR_NOT_FINISHED) {
        ESP_LOGW(TAG, "Event delivery failed session=%lu: %s", (unsigned long)event->session_id, esp_err_to_name(err));
    }
    return err;
}

static void reset_output(session_t *s)
{
    s->output_length = 0;
    s->discarded = false;
    if (s->output) {
        s->output[0] = 0;
    }
}

static void append_output(agent_host_handle_t h, session_t *s, const char *text)
{
    if (!text || s->discarded || s->suppressed) {
        return;
    }
    size_t length = strlen(text);
    if (length > h->config.max_output_bytes - s->output_length) {
        s->discarded = true;
        return;
    }
    size_t size = s->output_length + length + 1;
    if (size > s->output_capacity) {
        size_t capacity = s->output_capacity ? s->output_capacity : 256;
        while (capacity < size) {
            capacity *= 2;
        }
        if (capacity > h->config.max_output_bytes + 1) {
            capacity = h->config.max_output_bytes + 1;
        }
        char *output = realloc(s->output, capacity);
        if (!output) {
            s->discarded = true;
            return;
        }
        s->output = output;
        s->output_capacity = capacity;
    }
    memcpy(s->output + s->output_length, text, length + 1);
    s->output_length += length;
}

static void clear_request(session_t *s)
{
    s->request_id = 0;
    s->operation_pending = false;
    free(s->operation);
    s->operation = NULL;
}

static void begin_request(session_t *s, const claw_agent_input_requested_event_t *request)
{
    clear_request(s);
    s->request_id = request->request_id;
    s->operation_pending = request->kind == CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL;
    if (!s->operation_pending) {
        return;
    }
    // Keep the authority check even if no display snapshot can be allocated.
    const char *name = request->tool_call.name, *args = request->tool_call.arguments_json;
    if (!name || !args || strlen(name) >= sizeof(s->operation->api) || strlen(args) >= sizeof(s->operation->arguments)) {
        return;
    }
    s->operation = calloc(1, sizeof(*s->operation));
    if (s->operation) {
        s->operation->request_id = s->request_id;
        s->operation->code = APPROVAL_CODE_MIN + esp_random() % APPROVAL_CODE_COUNT;
        strcpy(s->operation->api, name);
        strcpy(s->operation->arguments, args);
    }
}

bool agent_host_session_operation(agent_host_handle_t h, uint32_t id, agent_host_operation_t *out)
{
    if (!h || !id || !out) {
        return false;
    }
    lock(h);
    session_t *s = find(h, id);
    bool found = !h->stopping && s && s->open && !s->closing && !s->deleted && !s->publishing_request && s->operation;
    if (found) {
        *out = *s->operation;
    }
    unlock(h);
    return found;
}

// Called with the service lock held; releases it around the borrowed callback.
static void process_event(agent_host_handle_t h, session_t *s, const claw_agent_event_t *event)
{
    agent_host_event_t view = {.kind = AGENT_HOST_STREAM,
                               .session_id = s->id,
                               .turn_id = s->turn_id,
                               .event = event,
                               .route = &s->active
                              };
    claw_agent_event_t error = {.kind = CLAW_AGENT_EVENT_KIND_ERROR};
    const bool observe = !s->output_pending;
    bool publish = true;
    switch (event->kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED:
        reset_output(s);
        s->suppressed = false;
        s->turn_did_work = false;
        s->turn_failure = AGENT_HOST_TURN_NONE;
        h->last_result = AGENT_HOST_TURN_NONE;
        h->completed_at_us = 0;
        s->turn_id = event->data.turn_started.turn_id;
        s->last_turn_id = s->turn_id;
        view.turn_id = s->turn_id;
        s->sender[0] = 0;
        if (event->data.turn_started.origin == CLAW_AGENT_TURN_ORIGIN_USER) {
            memset(&s->active, 0, sizeof(s->active));
            s->active_route_valid = false;
            if (s->head) {
                pending_t *p = s->head;
                s->active = p->route;
                strcpy(s->sender, p->sender);
                s->active_route_valid = true;
                s->head = p->next;
                if (!s->head) {
                    s->tail = NULL;
                }
                s->pending_count--;
                free(p);
            }
        } else {
            memset(&s->active, 0, sizeof(s->active));
            s->active_route_valid = false;
            uint32_t source = event->data.turn_started.source_turn_id;
            bool found = false;
            for (size_t i = 0; source && i < ROUTE_HISTORY_ITEMS; i++) {
                if (h->routes[i].session_id == s->id && h->routes[i].turn_id == source) {
                    s->active = h->routes[i].route;
                    found = s->active_route_valid = true;
                    break;
                }
            }
            if (!found && source) {
                ESP_LOGW(TAG, "No retained reply route for detached turn");
            }
        }
        remember_route(h, s);
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN:
        if (!s->operation_pending || s->request_id != event->data.withdrawn_request_id) {
            return;
        }
        view.kind = AGENT_HOST_RESPONDED;
        view.request_id = s->request_id;
        view.event = NULL;
        clear_request(s);
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
        begin_request(s, &event->data.input_requested);
        view.approval_code = s->operation ? s->operation->code : 0;
        s->publishing_request = true;
        view.request_id = s->request_id;
        break;
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
        append_output(h, s, event->data.text_delta.text);
        publish = h->config.emit_output_deltas && !s->discarded && !s->suppressed;
        break;
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
        s->turn_did_work = true;
        if (s->discarded) {
            s->turn_failure = AGENT_HOST_TURN_FAILED;
            error.data.error.message = "Agent output exceeded its buffer budget or could not be allocated";
            view.event = &error;
        } else if (!s->suppressed && s->output_length) {
            view.text = s->output;
        } else {
            publish = false;
        }
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        reset_output(s);
        s->suppressed = true;
        s->turn_failure = AGENT_HOST_TURN_FAILED;
        break;
    case CLAW_AGENT_EVENT_KIND_ITERATION_STARTED:
    case CLAW_AGENT_EVENT_KIND_TOOL_STARTED:
        s->turn_did_work = true;
        break;
    case CLAW_AGENT_EVENT_KIND_CANCELLED:
    case CLAW_AGENT_EVENT_KIND_INTERRUPTED:
        if (s->turn_failure != AGENT_HOST_TURN_FAILED) {
            s->turn_failure = event->kind == CLAW_AGENT_EVENT_KIND_CANCELLED
                              ? AGENT_HOST_TURN_CANCELLED : AGENT_HOST_TURN_INTERRUPTED;
        }
        break;
    case CLAW_AGENT_EVENT_KIND_CLOSED:
        s->closing = true;
        break;
    case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
    case CLAW_AGENT_EVENT_KIND_REASONING_END:
    case CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END:
    case CLAW_AGENT_EVENT_KIND_ITERATION_ENDED:
        publish = false;
        break;
    default:
        break;
    }
    unlock(h);
    esp_err_t publication = publish ? notify(h, &view, observe) : ESP_OK;
    size_t active_subagents = 0;
    if (event->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED || event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        if (claw_agent_try_get_active_subagents(&active_subagents) == ESP_ERR_NOT_FINISHED) {
            vTaskDelay(1);
            if (claw_agent_try_get_active_subagents(&active_subagents) != ESP_OK) {
                active_subagents = 0;
            }
        }
    }
    lock(h);
    if (event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END && publish && publication == ESP_ERR_NOT_FINISHED && !h->stopping) {
        // Nothing was accepted. Pin the existing bounded output and route; only
        // this Session pauses stream reads while other Sessions continue.
        s->output_pending = true;
        s->output_retry_us = esp_timer_get_time() + (int64_t)STREAM_POLL_MS * 1000;
        return;
    }
    s->output_pending = false;
    s->publishing_request = false;
    if (event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END) {
        reset_output(s);
    }
    if (event->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED || event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        reset_output(s);
        clear_request(s);
        s->turn_id = 0;
        if (view.turn_id && (event->kind == CLAW_AGENT_EVENT_KIND_CLOSED ||
                             event->data.turn_ended.turn_id == view.turn_id)) {
            finish_activity_locked(h, s, active_subagents);
        }
        memset(&s->active, 0, sizeof(s->active));
        s->active_route_valid = false;
    }
    if (event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        s->open = s->closing = false;
        clear_pending(s);
        free(s->output);
        s->output = NULL;
        s->output_capacity = 0;
        s->last_turn_id = 0;
        forget_routes(h, s->id);
    }
}

static void remove_pending(session_t *s, pending_t *item)
{
    pending_t **link = &s->head, *previous = NULL;
    while (*link && *link != item) {
        previous = *link;
        link = &(*link)->next;
    }
    if (*link) {
        *link = item->next;
        if (s->tail == item) {
            s->tail = previous;
        }
        s->pending_count--;
        free(item);
    }
}

// User controls may query/reenter this service, just like event callbacks.
// Call without the service lock and reject lifecycle self-joins.
static bool input_stopped(agent_host_handle_t h, const agent_host_input_control_t *control)
{
    agent_host_handle_t previous = callback_service;
    callback_service = h;
    bool stopped = control->stop_requested && control->stop_requested(control->stop_ctx);
    callback_service = previous;
    return stopped;
}

// Existing stream worker owns receipt retirement. Do not drain this stream
// until acceptance is known: TURN_STARTED may already be buffered by Rust.
static bool poll_input(agent_host_handle_t h, session_t *s)
{
    if (!s->input_operation) {
        return true;
    }
    agent_host_input_control_t control = s->input_control;
    // Only this worker retires receipts/removes sessions, so the operation pins
    // s while the caller's cancellation callback runs outside the mutex.
    unlock(h);
    bool stopped = input_stopped(h, &control);
    lock(h);
    if (stopped || h->stopping || s->closing ||
            (control.deadline_us && esp_timer_get_time() >= control.deadline_us)) {
        (void)claw_agent_session_input_cancel(s->input_operation);
    }
    esp_err_t result = ESP_FAIL;
    esp_err_t err = claw_agent_session_input_poll(s->input_operation, &result);
    if (err == ESP_ERR_NOT_FINISHED) {
        return false;
    }
    if (err != ESP_OK) {
        result = err;
    }
    if (result != ESP_OK && s->input_route) {
        remove_pending(s, s->input_route);
    }
    uint32_t request = s->input_request;
    s->input_operation = 0;
    s->input_route = NULL;
    if (result == ESP_OK && request) {
        clear_request(s);
    }
    unlock(h);
    agent_host_handle_t previous = callback_service;
    callback_service = h;
    if (result == ESP_OK && request) {
        const agent_host_event_t event = {.kind = AGENT_HOST_RESPONDED, .session_id = s->id,
                                          .request_id = request
                                         };
        (void)notify(h, &event, true);
    }
    control.complete(result, control.complete_ctx);
    callback_service = previous;
    lock(h);
    return !s->input_operation;
}

static void worker(void *arg)
{
    agent_host_handle_t h = arg;
    for (;;) {
        bool active = false, progress = false;
        lock(h);
        for (size_t i = 0; i < h->config.max_sessions; ++i) {
            session_t *s = h->sessions[i];
            if (!s) {
                continue;
            }
            if (!poll_input(h, s)) {
                active = true;
                continue;
            }
            if (s->output_pending) {
                if (h->stopping || esp_timer_get_time() >= s->output_retry_us) {
                    const claw_agent_event_t end = {.kind = CLAW_AGENT_EVENT_KIND_OUTPUT_END};
                    process_event(h, s, &end);
                }
                if (s->output_pending) {
                    active = true;
                    continue;
                }
            }
            // A callback (or another caller during it) may submit a new input.
            // Recheck the receipt barrier after every borrowed event callback.
            for (unsigned n = 0; s->open && !s->input_operation && !s->output_pending && n < STREAM_EVENTS_PER_PASS; ++n) {
                claw_agent_event_t event = {0};
                esp_err_t err = claw_agent_session_receive(s->id, &event, 0);
                if (err == ESP_ERR_TIMEOUT) {
                    break;
                }
                progress = true;
                if (err != ESP_OK) {
                    bool terminal = err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_STATE;
                    if (terminal) {
                        s->closing = true;    // Reject reentrant input before reporting the stream error.
                    }
                    claw_agent_event_t failure = {.kind = CLAW_AGENT_EVENT_KIND_ERROR,
                                                  .data.error.message = "Agent event stream is unavailable"
                                                 };
                    if (!s->receive_failed) {
                        s->receive_failed = true;
                        process_event(h, s, &failure);
                    }
                    if (terminal) {
                        failure.kind = CLAW_AGENT_EVENT_KIND_CLOSED;
                        process_event(h, s, &failure);
                    } else if (!s->closing) {
                        // A failed FFI allocation may consume one event while leaving
                        // its stream alive. Close it and retain ownership until drained.
                        if (claw_agent_session_close(s->id) == ESP_OK) {
                            s->closing = true;
                        }
                    }
                    break;
                }
                process_event(h, s, &event);
                claw_agent_event_free(&event);
            }
            active |= s->open || s->input_operation;
            if (s->deleted && !s->open && !s->input_operation) {
                remove_session(h, s);
            }
        }
        resolve_waiters(h);
        bool done = h->stopping && !active && !h->route_waits;
        unlock(h);
        if (done) {
            break;
        }
        // Fair bounded bursts; every stream gets a pass, including under heavy output.
        if (progress) {
            vTaskDelay(pdMS_TO_TICKS(1));
        } else {
            xSemaphoreTake(h->wake, pdMS_TO_TICKS(STREAM_POLL_MS));
        }
    }
    atomic_store(&h->running, false);
    claw_task_delete(NULL);
}

esp_err_t agent_host_create(const agent_host_config_t *config, agent_host_handle_t *out)
{
    if (!config || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!config->max_sessions || config->max_sessions > 512 || !config->max_streams ||
            config->max_streams > config->max_sessions || !config->max_pending_inputs || config->max_pending_inputs > 128 ||
            !config->max_output_bytes || config->max_output_bytes > 256 * 1024) {
        ESP_LOGE(TAG, "Invalid session limits");
        return ESP_ERR_INVALID_ARG;
    }
    agent_host_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->config = *config;
    h->sessions = calloc(h->config.max_sessions, sizeof(*h->sessions));
    h->routes = calloc(ROUTE_HISTORY_ITEMS, sizeof(*h->routes));
    h->mutex = xSemaphoreCreateMutex();
    h->observer_lock = xSemaphoreCreateMutex();
    h->wake = xSemaphoreCreateCounting(1, 0);
    atomic_init(&h->running, false);
    if (!h->sessions || !h->routes || !h->mutex || !h->observer_lock || !h->wake) {
        goto no_memory;
    }
    const claw_task_config_t task = {.name = "agent_events",
                                     .stack_size = SERVICE_STACK_BYTES,
                                     .priority = 2,
                                     .core_id = tskNO_AFFINITY,
                                     .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                    };
    atomic_store(&h->running, true);
    if (claw_task_create(&task, worker, h, NULL) != pdPASS) {
        goto no_memory;
    }
    *out = h;
    return ESP_OK;
no_memory:
    if (h->mutex) {
        vSemaphoreDelete(h->mutex);
    }
    if (h->observer_lock) {
        vSemaphoreDelete(h->observer_lock);
    }
    if (h->wake) {
        vSemaphoreDelete(h->wake);
    }
    free(h->routes);
    free(h->sessions);
    free(h);
    return ESP_ERR_NO_MEM;
}

esp_err_t agent_host_stop(agent_host_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (callback_service == h) {
        return ESP_ERR_INVALID_STATE;
    }
    lock(h);
    h->stopping = true;
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        session_t *s = h->sessions[i];
        if (s && s->open && !s->closing) {
            esp_err_t err = claw_agent_session_close(s->id);
            if (err == ESP_OK) {
                s->closing = true;
            }
        }
    }
    unlock(h);
    xSemaphoreGive(h->wake);
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (atomic_load(&h->running)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(STREAM_POLL_MS));
    }
    return ESP_OK;
}

esp_err_t agent_host_delete(agent_host_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    if (atomic_load(&h->running) || callback_service == h) {
        return ESP_ERR_INVALID_STATE;
    }
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        if (h->sessions[i]) {
            remove_session(h, h->sessions[i]);
        }
    }
    vSemaphoreDelete(h->mutex);
    vSemaphoreDelete(h->observer_lock);
    vSemaphoreDelete(h->wake);
    free(h->routes);
    free(h->sessions);
    free(h);
    return ESP_OK;
}

esp_err_t agent_host_add_observer(agent_host_handle_t h, agent_host_observer_cb_t cb, void *user_ctx)
{
    if (!h || !cb) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTake(h->observer_lock, portMAX_DELAY);
    for (size_t i = 0; i < AGENT_HOST_MAX_OBSERVERS; ++i) {
        if (!h->observers[i].cb) {
            h->observers[i] = (observer_t) {
                .cb = cb, .ctx = user_ctx
            };
            err = ESP_OK;
            break;
        }
    }
    xSemaphoreGive(h->observer_lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Observer table full");
    }
    return err;
}

esp_err_t agent_host_remove_observer(agent_host_handle_t h, agent_host_observer_cb_t cb, void *user_ctx)
{
    if (!h || !cb) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    xSemaphoreTake(h->observer_lock, portMAX_DELAY);
    for (size_t i = 0; i < AGENT_HOST_MAX_OBSERVERS; ++i) {
        if (h->observers[i].cb == cb && h->observers[i].ctx == user_ctx) {
            memmove(&h->observers[i], &h->observers[i + 1], (AGENT_HOST_MAX_OBSERVERS - i - 1) * sizeof(observer_t));
            h->observers[AGENT_HOST_MAX_OBSERVERS - 1] = (observer_t) {
                0
            };
            err = ESP_OK;
            break;
        }
    }
    xSemaphoreGive(h->observer_lock);
    return err;
}

esp_err_t agent_host_session_create(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                    claw_agent_session_persistence_t persistence, uint32_t *out_id)
{
    if (!h || !valid_context(ctx) || !out_id) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    if (h->stopping) {
        unlock(h);
        return ESP_ERR_INVALID_STATE;
    }
    session_t *s = allocate_session(h, ctx);
    esp_err_t err = s ? claw_agent_session_create(persistence, &s->id) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        *out_id = s->id;
    } else if (s) {
        remove_session(h, s);
    }
    unlock(h);
    return err;
}

esp_err_t agent_host_session_open(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                  uint32_t id)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    session_t *s = find(h, id);
    esp_err_t err = authorize(s, ctx, id);
    if (err == ESP_OK && (h->stopping || (s && (s->closing || s->deleted)))) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK && s && s->open) {
        unlock(h);
        return ESP_OK;
    }
    size_t streams = 0;
    for (size_t i = 0; i < h->config.max_sessions; ++i) {
        streams += h->sessions[i] && h->sessions[i]->open;
    }
    if (err == ESP_OK && streams >= h->config.max_streams) {
        err = ESP_ERR_NO_MEM;
    }
    bool allocated = false;
    if (err == ESP_OK && !s) {
        s = allocate_session(h, ctx);
        allocated = true;
        if (s) {
            s->id = id;
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        err = claw_agent_session_open(id); // Rejects streams already owned by other C consumers.
        if (err == ESP_OK) {
            s->open = true;
            s->receive_failed = false;
        }
    }
    if (allocated && s && err != ESP_OK) {
        remove_session(h, s);
    }
    unlock(h);
    if (err == ESP_OK) {
        xSemaphoreGive(h->wake);
    }
    return err;
}

esp_err_t agent_host_session_list(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                  uint32_t *ids, size_t capacity, size_t *count)
{
    if (!h || !valid_context(ctx) || !count || (capacity && !ids)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    esp_err_t err = ESP_OK;
    if (h->stopping) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!restricted(ctx)) {
        err = claw_agent_session_list(ids, capacity, count);
    } else {
        *count = 0;
        for (size_t i = 0; i < h->config.max_sessions; ++i) {
            session_t *s = h->sessions[i];
            if (!s || s->deleted || !owns(s, ctx)) {
                continue;
            }
            if (*count < capacity) {
                ids[*count] = s->id;
            }
            ++*count;
        }
        if (*count > capacity) {
            err = ESP_ERR_INVALID_SIZE;
        }
    }
    unlock(h);
    return err;
}

static esp_err_t copy_route(const claw_execution_context_t *ctx, agent_host_reply_route_t *route)
{
    const char *channel = ctx->channel ? ctx->channel : "";
    const char *chat = ctx->chat_id ? ctx->chat_id : "";
    const char *correlation = ctx->correlation_id ? ctx->correlation_id : "";
    if (strlen(channel) >= sizeof(route->channel) || strlen(chat) >= sizeof(route->chat_id) ||
            strlen(correlation) >= sizeof(route->correlation_id) || (!!channel[0] != !!chat[0])) {
        return ESP_ERR_INVALID_SIZE;
    }
    strcpy(route->channel, channel);
    strcpy(route->chat_id, chat);
    strcpy(route->correlation_id, correlation);
    route->request_id = ctx->request_id;
    return ESP_OK;
}

static esp_err_t submit(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id,
                        const char *text, bool interrupt)
{
    if (!h || !valid_context(ctx) || !text) {
        return ESP_ERR_INVALID_ARG;
    }
    pending_t *p = calloc(1, sizeof(*p));
    if (!p) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = copy_route(ctx, &p->route);
    if (err != ESP_OK) {
        free(p);
        return err;
    }
    lock(h);
    session_t *s = find(h, id);
    err = authorize(s, ctx, id);
    if (err == ESP_OK && (h->stopping || !s || !s->open || s->closing || s->deleted)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK && s->input_operation) {
        err = ESP_ERR_NOT_FINISHED;
    }
    if (err == ESP_OK && s->pending_count >= h->config.max_pending_inputs) {
        err = ESP_ERR_NO_MEM;
    }
    // TURN_STARTED cannot consume a route until the Rust actor accepts this input.
    if (err == ESP_OK && interrupt) {
        err = claw_agent_session_interrupt(id);
    }
    if (err == ESP_OK) {
        err = claw_agent_session_submit(id, text);
    }
    if (err == ESP_OK) {
        if (s->tail) {
            s->tail->next = p;
        } else {
            s->head = p;
        }
        s->tail = p;
        s->pending_count++;
        p = NULL;
    }
    unlock(h);
    free(p);
    if (err == ESP_OK) {
        xSemaphoreGive(h->wake);
    }
    return err;
}

esp_err_t agent_host_session_submit(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                    uint32_t id, const char *text)
{
    return submit(h, ctx, id, text, false);
}

esp_err_t agent_host_session_input(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                   uint32_t id, uint32_t request_id, const char *text)
{
    return request_id ? agent_host_session_respond(h, ctx, id, request_id, text)
           : submit(h, ctx, id, text, true);
}

esp_err_t agent_host_session_input_async(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                         uint32_t id, uint32_t request_id, const char *text,
                                         const agent_host_input_control_t *control)
{
    if (!h || !valid_context(ctx) || !text || !control || !control->complete) {
        return ESP_ERR_INVALID_ARG;
    }
    if (input_stopped(h, control)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_NOT_FINISHED;
    }
    session_t *s = find(h, id);
    esp_err_t err = authorize(s, ctx, id);
    if (err == ESP_OK && (h->stopping || !s || !s->open || s->closing || s->deleted)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK && s->input_operation) {
        err = ESP_ERR_NOT_FINISHED;
    }
    if (err == ESP_OK && request_id && (s->publishing_request || s->request_id != request_id)) {
        err = ESP_ERR_INVALID_STATE;
    }
    // Editable router actions must never decide an operation approval.
    if (err == ESP_OK && request_id && s->operation_pending) {
        err = ESP_ERR_NOT_ALLOWED;
    }
    if (err == ESP_OK && !request_id && s->pending_count >= h->config.max_pending_inputs) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && control->deadline_us && esp_timer_get_time() >= control->deadline_us) {
        err = ESP_ERR_TIMEOUT;
    }
    pending_t *p = NULL;
    if (err == ESP_OK && !request_id) {
        p = calloc(1, sizeof(*p));
        err = p ? copy_route(ctx, &p->route) : ESP_ERR_NO_MEM;
        if (err == ESP_OK && control->sender_id && strlcpy(p->sender, control->sender_id, sizeof(p->sender)) >= sizeof(p->sender)) {
            err = ESP_ERR_INVALID_SIZE;
        }
        if (err == ESP_OK) {
            if (s->tail) {
                s->tail->next = p;
            } else {
                s->head = p;
            }
            s->tail = p;
            s->pending_count++;
        } else {
            free(p);
            p = NULL;
        }
    }
    if (err == ESP_OK) {
        claw_agent_input_mode_t mode = request_id ? CLAW_AGENT_INPUT_RESPOND : CLAW_AGENT_INPUT_INTERRUPT;
        err = claw_agent_session_input_begin(id, mode, request_id, text, &s->input_operation);
        if (err == ESP_OK) {
            s->input_control = *control;
            s->input_control.sender_id = NULL;
            s->input_request = request_id;
            s->input_route = p;
        } else if (p) {
            remove_pending(s, p);
        }
    }
    unlock(h);
    if (err == ESP_OK) {
        xSemaphoreGive(h->wake);
    }
    return err;
}

static esp_err_t respond(agent_host_handle_t h, const claw_execution_context_t *ctx,
                         uint32_t id, uint32_t request_id, const char *text, const char *sender)
{
    if (!h || !text || !request_id) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    session_t *s = find(h, id);
    esp_err_t err = authorize(s, ctx, id);
    if (err == ESP_OK && (h->stopping || !s || !s->open || s->closing || s->deleted || s->publishing_request ||
                          s->input_operation || s->request_id != request_id)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        if (sender && (!s->active_route_valid || strcmp(s->active.channel, ctx->channel) || strcmp(s->active.chat_id, ctx->chat_id))) {
            err = ESP_ERR_NOT_ALLOWED;
        } else if (s->operation_pending && sender) {
            if (!s->operation || !s->sender[0] || strcmp(s->sender, sender)) {
                err = ESP_ERR_NOT_ALLOWED;
            } else {
                char confirm[24], decision[32];
                snprintf(confirm, sizeof(confirm), "确认 %u", (unsigned)s->operation->code);
                // Group mentions may leave whitespace around a reply.
                const char *space = " \t\r\n";
                text += strspn(text, space);
                size_t n = strlen(text);
                while (n && strchr(space, text[n - 1])) {
                    --n;
                }
                bool allow = n == strlen(confirm) && !memcmp(text, confirm, n);
                if (!allow && (n != strlen("取消") || memcmp(text, "取消", n))) {
                    // Unrelated text and stale codes must not consume the request.
                    err = ESP_ERR_INVALID_ARG;
                } else {
                    snprintf(decision, sizeof(decision), "%s %" PRIu32, allow ? "allow" : "deny", request_id);
                    err = claw_agent_session_respond(id, request_id, decision);
                }
            }
        } else if (s->operation_pending && ctx->source != CLAW_EXECUTION_CONSOLE) {
            err = ESP_ERR_NOT_ALLOWED;
        } else {
            err = claw_agent_session_respond(id, request_id, text);
        }
    }
    if (err == ESP_OK) {
        clear_request(s);
    }
    unlock(h);
    if (err == ESP_OK) {
        const agent_host_event_t event = {
            .kind = AGENT_HOST_RESPONDED, .session_id = id, .request_id = request_id
        };
        (void)notify(h, &event, true);
    }
    return err;
}

esp_err_t agent_host_session_respond(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                     uint32_t id, uint32_t request_id, const char *text)
{
    return respond(h, ctx, id, request_id, text, NULL);
}

esp_err_t agent_host_session_respond_im(agent_host_handle_t h, const char *channel, const char *chat_id, const char *sender_id,
                                        uint32_t id, uint32_t request_id, const char *text)
{
    if (!channel || !channel[0] || !chat_id || !chat_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_SERVICE, .principal = "im", .channel = channel, .chat_id = chat_id};
    return respond(h, &ctx, id, request_id, text, sender_id ? sender_id : "");
}

typedef enum { CONTROL_INTERRUPT, CONTROL_CANCEL, CONTROL_CLOSE, CONTROL_DELETE } control_t;
static esp_err_t control(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id, control_t op)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    session_t *s = find(h, id);
    esp_err_t err = authorize(s, ctx, id);
    if (err == ESP_OK && (h->stopping || (s && s->deleted))) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK && op != CONTROL_DELETE && (!s || !s->open || s->closing)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        switch (op) {
        case CONTROL_INTERRUPT:
            err = claw_agent_session_interrupt(id);
            break;
        case CONTROL_CANCEL:
            err = claw_agent_session_cancel(id);
            break;
        case CONTROL_CLOSE:
            err = claw_agent_session_close(id);
            break;
        case CONTROL_DELETE:
            err = claw_agent_session_delete(id);
            break;
        }
        if (err == ESP_OK && s) {
            if (op == CONTROL_CLOSE) {
                s->closing = true;
            }
            if (op == CONTROL_DELETE) {
                s->deleted = true;
                s->closing = s->open;
            }
        }
    }
    unlock(h);
    if (err == ESP_OK && op == CONTROL_DELETE) {
        const agent_host_event_t event = {.kind = AGENT_HOST_DELETED, .session_id = id};
        (void)notify(h, &event, true);
    }
    return err;
}
#define CONTROL_API(name, op)                                                                                          \
    esp_err_t agent_host_session_##name(agent_host_handle_t h, const claw_execution_context_t *ctx,    \
                                                uint32_t id)                                                           \
    {                                                                                                                  \
        return control(h, ctx, id, op);                                                                                \
    }
CONTROL_API(interrupt, CONTROL_INTERRUPT)
CONTROL_API(cancel, CONTROL_CANCEL)
CONTROL_API(close, CONTROL_CLOSE)
CONTROL_API(delete, CONTROL_DELETE)
#undef CONTROL_API
esp_err_t agent_host_get_route(agent_host_handle_t h, uint32_t id, uint32_t turn_id,
                               agent_host_reply_route_t *out)
{
    if (!h || !id || !turn_id || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    esp_err_t err = route_locked(h, id, turn_id, out);
    unlock(h);
    return err;
}

esp_err_t agent_host_resolve_route(agent_host_handle_t h, uint32_t id, uint32_t turn,
                                   claw_agent_route_cb_t callback, void *ctx)
{
    if (!h || !id || !turn || !callback) {
        return ESP_ERR_INVALID_ARG;
    }
    route_wait_t *wait = calloc(1, sizeof(*wait));
    if (!wait) {
        return ESP_ERR_NO_MEM;
    }
    wait->session_id = id;
    wait->turn_id = turn;
    wait->callback = callback;
    wait->ctx = ctx;
    wait->deadline_us = esp_timer_get_time() + (int64_t)ROUTE_WAIT_MS * 1000;
    // Other service calls may hold this lock while waiting for the Rust actor.
    // Its executor must never block on that lock from a tool future.
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        free(wait);
        return ESP_ERR_NOT_FINISHED;
    }
    wait->result = route_locked(h, id, turn, &wait->route);
    if (wait->result != ESP_ERR_NOT_FINISHED) {
        unlock(h);
        route_notify(h, wait);
        return ESP_OK;
    }
    if (h->route_wait_count >= ROUTE_WAIT_ITEMS) {
        unlock(h);
        free(wait);
        return ESP_ERR_NO_MEM;
    }
    wait->next = h->route_waits;
    h->route_waits = wait;
    h->route_wait_count++;
    unlock(h);
    xSemaphoreGive(h->wake);
    return ESP_OK;
}
