/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "agent_ffi_double.h"

#define MOCK_MAX_SESSIONS 64

typedef struct queued_t {
    claw_agent_event_t event;
    struct queued_t *next;
} queued_t;
typedef struct {
    uint32_t id;
    bool live, open;
    queued_t *head, *tail;
} mock_session_t;
static mock_session_t sessions[MOCK_MAX_SESSIONS];
static pthread_mutex_t mock_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t next_id = UINT32_MAX - 100;
static atomic_uint interrupts, serial;
static atomic_bool input_cancelled;
atomic_uint submits, responses, frees, allocated, interrupt_order, submit_order;
atomic_bool fail_submit, hold_close, hold_submit, submit_held, hold_input;
atomic_uint receive_failure_id, terminal_failure_id;
uint64_t input_token;

esp_err_t claw_agent_session_input_begin(uint32_t id, uint32_t request, const char *text, uint64_t *out)
{
    assert(id && text);
    (void)request;
    if (atomic_load(&fail_submit)) {
        return ESP_FAIL;
    }
    *out = ++input_token;
    atomic_store(&input_cancelled, false);
    return ESP_OK;
}

esp_err_t claw_agent_session_input_poll(uint64_t operation, esp_err_t *out)
{
    assert(operation == input_token);
    if (atomic_load(&hold_input)) {
        return ESP_ERR_NOT_FINISHED;
    }
    *out = atomic_load(&input_cancelled) ? ESP_ERR_INVALID_STATE : ESP_OK;
    return ESP_OK;
}

esp_err_t claw_agent_session_input_cancel(uint64_t operation)
{
    assert(operation == input_token);
    atomic_store(&input_cancelled, true);
    return ESP_OK;
}

static mock_session_t *find(uint32_t id)
{
    for (size_t i = 0; i < MOCK_MAX_SESSIONS; ++i) {
        if (sessions[i].id == id) {
            return &sessions[i];
        }
    }
    return NULL;
}

static char *copy(const char *s)
{
    atomic_fetch_add(&allocated, 1);
    return strdup(s);
}

static void enqueue(mock_session_t *s, const claw_agent_event_t *event)
{
    assert(s && s->open);
    queued_t *item = calloc(1, sizeof(*item));
    assert(item);
    item->event = *event;
    switch (event->kind) {
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
    case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
        item->event.data.text_delta.text = copy(event->data.text_delta.text);
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        item->event.data.error.message = copy(event->data.error.message);
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
        item->event.data.input_requested.reason = copy("need access");
        item->event.data.input_requested.tool_call.id = copy("call-1");
        item->event.data.input_requested.tool_call.name = copy("lua_exec");
        item->event.data.input_requested.tool_call.arguments_json = copy("{}");
        break;
    default:
        break;
    }
    if (s->tail) {
        s->tail->next = item;
    } else {
        s->head = item;
    }
    s->tail = item;
}

void mock_enqueue(uint32_t id, const claw_agent_event_t *event)
{
    pthread_mutex_lock(&mock_lock);
    enqueue(find(id), event);
    pthread_mutex_unlock(&mock_lock);
}

bool mock_session_is_open(uint32_t id)
{
    pthread_mutex_lock(&mock_lock);
    mock_session_t *s = find(id);
    assert(s);
    bool open = s->open;
    pthread_mutex_unlock(&mock_lock);
    return open;
}

void mock_close_all_except(uint32_t keep)
{
    const claw_agent_event_t closed = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
    pthread_mutex_lock(&mock_lock);
    for (size_t i = 0; i < MOCK_MAX_SESSIONS; ++i) {
        if (sessions[i].open && sessions[i].id != keep) {
            enqueue(&sessions[i], &closed);
        }
    }
    pthread_mutex_unlock(&mock_lock);
}

void mock_emit(uint32_t id, claw_agent_event_kind_t kind, uint32_t value, const char *text)
{
    claw_agent_event_t event = {.kind = kind};
    switch (kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED:
        event.data.turn_started.turn_id = value;
        break;
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
        event.data.turn_ended.turn_id = value;
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
        event.data.input_requested.request_id = value;
        break;
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
    case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
        event.data.text_delta.text = (char *)text;
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        event.data.error.message = (char *)text;
        break;
    default:
        break;
    }
    mock_enqueue(id, &event);
}

esp_err_t claw_agent_session_create(claw_agent_session_persistence_t persistence, uint32_t *out)
{
    if (persistence > CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&mock_lock);
    for (size_t i = 0; i < MOCK_MAX_SESSIONS; ++i) {
        if (!sessions[i].id) {
            sessions[i].id = ++next_id;
            sessions[i].live = true;
            *out = sessions[i].id;
            pthread_mutex_unlock(&mock_lock);
            return ESP_OK;
        }
    }
    pthread_mutex_unlock(&mock_lock);
    return ESP_ERR_NO_MEM;
}

esp_err_t claw_agent_session_open(uint32_t id)
{
    pthread_mutex_lock(&mock_lock);
    mock_session_t *s = find(id);
    esp_err_t err = !s || !s->live ? ESP_ERR_NOT_FOUND : s->open ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        s->open = true;
    }
    pthread_mutex_unlock(&mock_lock);
    return err;
}

esp_err_t claw_agent_session_list(uint32_t *ids, size_t capacity, size_t *count)
{
    pthread_mutex_lock(&mock_lock);
    *count = 0;
    for (size_t i = 0; i < MOCK_MAX_SESSIONS; ++i) {
        if (sessions[i].live) {
            if (*count < capacity) {
                ids[*count] = sessions[i].id;
            }
            ++*count;
        }
    }
    pthread_mutex_unlock(&mock_lock);
    return *count > capacity ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

esp_err_t claw_agent_session_submit(uint32_t id, const char *text)
{
    assert(text);
    if (atomic_load(&hold_submit)) {
        atomic_store(&submit_held, true);
        while (atomic_load(&hold_submit)) {
            usleep(1000);
        }
    }
    pthread_mutex_lock(&mock_lock);
    mock_session_t *s = find(id);
    assert(s && s->open);
    pthread_mutex_unlock(&mock_lock);
    atomic_fetch_add(&submits, 1);
    atomic_store(&submit_order, atomic_fetch_add(&serial, 1) + 1);
    return atomic_load(&fail_submit) ? ESP_FAIL : ESP_OK;
}

esp_err_t claw_agent_session_interrupt(uint32_t id)
{
    assert(id);
    atomic_fetch_add(&interrupts, 1);
    atomic_store(&interrupt_order, atomic_fetch_add(&serial, 1) + 1);
    return ESP_OK;
}

esp_err_t claw_agent_session_cancel(uint32_t id)
{
    assert(id);
    return ESP_OK;
}

esp_err_t claw_agent_session_respond(uint32_t id, uint32_t request, const char *text)
{
    assert(id && request && text);
    atomic_fetch_add(&responses, 1);
    return ESP_OK;
}

esp_err_t claw_agent_session_close(uint32_t id)
{
    pthread_mutex_lock(&mock_lock);
    mock_session_t *s = find(id);
    if (!s || !s->open) {
        pthread_mutex_unlock(&mock_lock);
        return ESP_ERR_NOT_FOUND;
    }
    if (!atomic_load(&hold_close)) {
        claw_agent_event_t event = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
        enqueue(s, &event);
    }
    pthread_mutex_unlock(&mock_lock);
    return ESP_OK;
}

esp_err_t claw_agent_session_delete(uint32_t id)
{
    pthread_mutex_lock(&mock_lock);
    mock_session_t *s = find(id);
    if (!s || !s->live) {
        pthread_mutex_unlock(&mock_lock);
        return ESP_ERR_NOT_FOUND;
    }
    s->live = false;
    if (s->open) {
        claw_agent_event_t event = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
        enqueue(s, &event);
    }
    pthread_mutex_unlock(&mock_lock);
    return ESP_OK;
}

esp_err_t claw_agent_session_receive(uint32_t id, claw_agent_event_t *out, uint32_t timeout_ms)
{
    assert(timeout_ms == 0);
    unsigned expected = id;
    if (atomic_compare_exchange_strong(&terminal_failure_id, &expected, 0)) {
        pthread_mutex_lock(&mock_lock);
        find(id)->open = false;
        pthread_mutex_unlock(&mock_lock);
        return ESP_ERR_NOT_FOUND;
    }
    expected = id;
    if (atomic_compare_exchange_strong(&receive_failure_id, &expected, 0)) {
        return ESP_ERR_NO_MEM;
    }
    pthread_mutex_lock(&mock_lock);
    mock_session_t *s = find(id);
    if (!s || !s->open) {
        pthread_mutex_unlock(&mock_lock);
        return ESP_ERR_NOT_FOUND;
    }
    if (!s->head) {
        pthread_mutex_unlock(&mock_lock);
        return ESP_ERR_TIMEOUT;
    }
    queued_t *item = s->head;
    *out = item->event;
    s->head = item->next;
    if (!s->head) {
        s->tail = NULL;
    }
    free(item);
    if (out->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        s->open = false;
    }
    pthread_mutex_unlock(&mock_lock);
    return ESP_OK;
}

static void release(char *p)
{
    if (p) {
        atomic_fetch_add(&frees, 1);
        free(p);
    }
}

void claw_agent_event_free(claw_agent_event_t *e)
{
    switch (e->kind) {
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
    case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
        release(e->data.text_delta.text);
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        release(e->data.error.message);
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
        release(e->data.input_requested.reason);
        release(e->data.input_requested.tool_call.id);
        release(e->data.input_requested.tool_call.name);
        release(e->data.input_requested.tool_call.arguments_json);
        break;
    default:
        break;
    }
    memset(e, 0, sizeof(*e));
    e->kind = CLAW_AGENT_EVENT_KIND_CLOSED;
}
