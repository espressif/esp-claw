/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_agent_double.h"

#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define DOUBLE_MAX_SESSIONS 64
// Session ids start near the top of the range so callers cannot rely on small or monotonic ids.
#define DOUBLE_FIRST_ID     (UINT32_MAX - 100)
#define DOUBLE_SKILL_ID     "demo"
#define DOUBLE_SKILL_ID_MAX 63
#define DOUBLE_HISTORY_LIMIT 50
#define DOUBLE_EMPTY_HISTORY "{\"messages\":[],\"total\":0,\"has_more\":false,\"next_before\":1,\"run_state\":\"idle\"}"

typedef struct double_event_t {
    claw_agent_event_t event;
    struct double_event_t *next;
} double_event_t;

typedef struct {
    uint32_t id;
    bool live;
    bool open;
    double_event_t *head;
    double_event_t *tail;
} double_session_t;

typedef struct {
    StaticSemaphore_t lock_storage;
    SemaphoreHandle_t lock;
    double_session_t sessions[DOUBLE_MAX_SESSIONS];
    uint32_t next_id;
    atomic_uint serial;
    atomic_bool input_cancelled;
} double_runtime_t;

claw_agent_double_state_t claw_agent_double;
static double_runtime_t s_runtime = {.next_id = DOUBLE_FIRST_ID};

void __wrap_claw_agent_event_free(claw_agent_event_t *event);

static void lock(void)
{
    if (!s_runtime.lock) {
        s_runtime.lock = xSemaphoreCreateMutexStatic(&s_runtime.lock_storage);
    }
    xSemaphoreTake(s_runtime.lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_runtime.lock);
}

static double_session_t *find(uint32_t id)
{
    for (size_t i = 0; i < DOUBLE_MAX_SESSIONS; ++i) {
        if (s_runtime.sessions[i].id == id) {
            return &s_runtime.sessions[i];
        }
    }
    return NULL;
}

static char *copy(const char *text)
{
    atomic_fetch_add(&claw_agent_double.allocated, 1);
    char *out = strdup(text);
    assert(out);
    return out;
}

static void release(char *text)
{
    if (text) {
        atomic_fetch_add(&claw_agent_double.frees, 1);
        free(text);
    }
}

static void enqueue(double_session_t *session, const claw_agent_event_t *event)
{
    assert(session && session->open);
    double_event_t *item = calloc(1, sizeof(*item));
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
    if (session->tail) {
        session->tail->next = item;
    } else {
        session->head = item;
    }
    session->tail = item;
}

void claw_agent_double_reset(void)
{
    lock();
    for (size_t i = 0; i < DOUBLE_MAX_SESSIONS; ++i) {
        double_event_t *item = s_runtime.sessions[i].head;
        while (item) {
            double_event_t *next = item->next;
            __wrap_claw_agent_event_free(&item->event);
            free(item);
            item = next;
        }
    }
    memset(s_runtime.sessions, 0, sizeof(s_runtime.sessions));
    s_runtime.next_id = DOUBLE_FIRST_ID;
    atomic_store(&s_runtime.input_cancelled, false);
    memset(&claw_agent_double, 0, sizeof(claw_agent_double));
    unlock();
}

void claw_agent_double_enqueue(uint32_t id, const claw_agent_event_t *event)
{
    lock();
    enqueue(find(id), event);
    unlock();
}

bool claw_agent_double_is_open(uint32_t id)
{
    lock();
    double_session_t *session = find(id);
    assert(session);
    bool open = session->open;
    unlock();
    return open;
}

void claw_agent_double_close_all_except(uint32_t keep)
{
    const claw_agent_event_t closed = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
    lock();
    for (size_t i = 0; i < DOUBLE_MAX_SESSIONS; ++i) {
        if (s_runtime.sessions[i].open && s_runtime.sessions[i].id != keep) {
            enqueue(&s_runtime.sessions[i], &closed);
        }
    }
    unlock();
}

void claw_agent_double_emit(uint32_t id, claw_agent_event_kind_t kind, uint32_t value, const char *text)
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
    claw_agent_double_enqueue(id, &event);
}

esp_err_t __wrap_claw_agent_session_input_begin(uint32_t id, claw_agent_input_mode_t mode,
                                                uint32_t request, const char *text, uint64_t *out)
{
    assert(id && text && out);
    if ((mode == CLAW_AGENT_INPUT_RESPOND && !request) ||
            ((mode == CLAW_AGENT_INPUT_APPEND || mode == CLAW_AGENT_INPUT_INTERRUPT) && request) ||
            (mode != CLAW_AGENT_INPUT_APPEND && mode != CLAW_AGENT_INPUT_INTERRUPT && mode != CLAW_AGENT_INPUT_RESPOND)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (atomic_load(&claw_agent_double.fail_submit)) {
        return ESP_FAIL;
    }
    *out = atomic_fetch_add(&claw_agent_double.input_token, 1) + 1;
    atomic_store(&s_runtime.input_cancelled, false);
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_input_poll(uint64_t operation, esp_err_t *out)
{
    assert(operation == atomic_load(&claw_agent_double.input_token));
    if (atomic_load(&claw_agent_double.hold_input)) {
        return ESP_ERR_NOT_FINISHED;
    }
    *out = atomic_load(&s_runtime.input_cancelled) ? ESP_ERR_INVALID_STATE : ESP_OK;
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_input_cancel(uint64_t operation)
{
    assert(operation == atomic_load(&claw_agent_double.input_token));
    atomic_store(&s_runtime.input_cancelled, true);
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_create(claw_agent_session_persistence_t persistence, uint32_t *out)
{
    if (persistence > CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    lock();
    for (size_t i = 0; i < DOUBLE_MAX_SESSIONS; ++i) {
        if (!s_runtime.sessions[i].id) {
            s_runtime.sessions[i].id = ++s_runtime.next_id;
            s_runtime.sessions[i].live = true;
            *out = s_runtime.sessions[i].id;
            err = ESP_OK;
            break;
        }
    }
    unlock();
    return err;
}

esp_err_t __wrap_claw_agent_session_open(uint32_t id)
{
    lock();
    double_session_t *session = find(id);
    esp_err_t err = !session || !session->live ? ESP_ERR_NOT_FOUND : session->open ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        session->open = true;
    }
    unlock();
    return err;
}

esp_err_t __wrap_claw_agent_session_list(uint32_t *ids, size_t capacity, size_t *count)
{
    lock();
    *count = 0;
    for (size_t i = 0; i < DOUBLE_MAX_SESSIONS; ++i) {
        if (s_runtime.sessions[i].live) {
            if (*count < capacity) {
                ids[*count] = s_runtime.sessions[i].id;
            }
            ++*count;
        }
    }
    unlock();
    return *count > capacity ? ESP_ERR_INVALID_SIZE : ESP_OK;
}

esp_err_t __wrap_claw_agent_session_submit(uint32_t id, const char *text)
{
    assert(text);
    if (atomic_load(&claw_agent_double.hold_submit)) {
        atomic_store(&claw_agent_double.submit_held, true);
        while (atomic_load(&claw_agent_double.hold_submit)) {
            vTaskDelay(1);
        }
    }
    lock();
    double_session_t *session = find(id);
    assert(session && session->open);
    unlock();
    atomic_fetch_add(&claw_agent_double.submits, 1);
    atomic_store(&claw_agent_double.submit_order, atomic_fetch_add(&s_runtime.serial, 1) + 1);
    return atomic_load(&claw_agent_double.fail_submit) ? ESP_FAIL : ESP_OK;
}

esp_err_t __wrap_claw_agent_session_interrupt(uint32_t id)
{
    assert(id);
    atomic_store(&claw_agent_double.interrupt_order, atomic_fetch_add(&s_runtime.serial, 1) + 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_cancel(uint32_t id)
{
    assert(id);
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_respond(uint32_t id, uint32_t request, const char *text)
{
    assert(id && request && text);
    atomic_fetch_add(&claw_agent_double.responses, 1);
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_close(uint32_t id)
{
    esp_err_t err = ESP_OK;
    lock();
    double_session_t *session = find(id);
    if (!session || !session->open) {
        err = ESP_ERR_NOT_FOUND;
    } else if (!atomic_load(&claw_agent_double.hold_close)) {
        const claw_agent_event_t closed = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
        enqueue(session, &closed);
    }
    unlock();
    return err;
}

esp_err_t __wrap_claw_agent_session_delete(uint32_t id)
{
    esp_err_t err = ESP_OK;
    lock();
    double_session_t *session = find(id);
    if (!session || !session->live) {
        err = ESP_ERR_NOT_FOUND;
    } else {
        session->live = false;
        if (session->open) {
            const claw_agent_event_t closed = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
            enqueue(session, &closed);
        }
    }
    unlock();
    return err;
}

esp_err_t __wrap_claw_agent_session_receive(uint32_t id, claw_agent_event_t *out, uint32_t timeout_ms)
{
    assert(timeout_ms == 0);
    unsigned expected = id;
    if (atomic_compare_exchange_strong(&claw_agent_double.terminal_failure_id, &expected, 0)) {
        lock();
        find(id)->open = false;
        unlock();
        return ESP_ERR_NOT_FOUND;
    }
    expected = id;
    if (atomic_compare_exchange_strong(&claw_agent_double.receive_failure_id, &expected, 0)) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    lock();
    double_session_t *session = find(id);
    if (!session || !session->open) {
        err = ESP_ERR_NOT_FOUND;
    } else if (!session->head) {
        err = ESP_ERR_TIMEOUT;
    } else {
        double_event_t *item = session->head;
        *out = item->event;
        session->head = item->next;
        if (!session->head) {
            session->tail = NULL;
        }
        free(item);
        if (out->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
            session->open = false;
        }
    }
    unlock();
    return err;
}

// Every live Session has an empty, idle history.
static const char *history_document(void)
{
    return claw_agent_double.history_json ? claw_agent_double.history_json : DOUBLE_EMPTY_HISTORY;
}

static esp_err_t check_history(uint32_t id, size_t limit, size_t size, const char *doc)
{
    if (!id || !size || !limit || limit > DOUBLE_HISTORY_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_fetch_add(&claw_agent_double.history_reads, 1);
    lock();
    double_session_t *session = find(id);
    bool live = session && session->live;
    unlock();
    if (!live) {
        return ESP_ERR_NOT_FOUND;
    }
    if (size < atomic_load(&claw_agent_double.history_min_bytes) || size <= strlen(doc)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_session_read_history(uint32_t id, size_t before, size_t limit, size_t max_size,
                                                 char **out)
{
    (void)before;
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *doc = history_document();
    esp_err_t err = check_history(id, limit, max_size, doc);
    *out = err == ESP_OK ? copy(doc) : NULL;
    return err;
}

void __wrap_claw_agent_history_free(char *page)
{
    release(page);
}

void __wrap_claw_agent_event_free(claw_agent_event_t *event)
{
    switch (event->kind) {
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
    case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
        release(event->data.text_delta.text);
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        release(event->data.error.message);
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
        release(event->data.input_requested.reason);
        release(event->data.input_requested.tool_call.id);
        release(event->data.input_requested.tool_call.name);
        release(event->data.input_requested.tool_call.arguments_json);
        break;
    default:
        break;
    }
    memset(event, 0, sizeof(*event));
    event->kind = CLAW_AGENT_EVENT_KIND_CLOSED;
}

// One skill, DOUBLE_SKILL_ID, is always installed.
esp_err_t __wrap_claw_agent_skills_reload(void)
{
    return ESP_OK;
}

esp_err_t __wrap_claw_agent_skills_list(char *buffer, size_t size)
{
    return snprintf(buffer, size, "%s", DOUBLE_SKILL_ID) < (int)size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

esp_err_t __wrap_claw_agent_skills_catalog(char *buffer, size_t size)
{
    return __wrap_claw_agent_skills_list(buffer, size);
}

esp_err_t __wrap_claw_agent_skill_document(const char *skill_id, char *buffer, size_t size)
{
    if (strcmp(skill_id, DOUBLE_SKILL_ID)) {
        return ESP_ERR_NOT_FOUND;
    }
    return snprintf(buffer, size, "# %s", DOUBLE_SKILL_ID) < (int)size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

// Mirrors the documented identifier rule: [A-Za-z0-9_-], 1..63 bytes.
bool __wrap_claw_agent_skill_id_is_valid(const char *skill_id)
{
    if (!skill_id) {
        return false;
    }
    size_t length = strlen(skill_id);
    for (size_t i = 0; i < length; ++i) {
        if (!isalnum((unsigned char)skill_id[i]) && skill_id[i] != '_' && skill_id[i] != '-') {
            return false;
        }
    }
    return length > 0 && length <= DOUBLE_SKILL_ID_MAX;
}

esp_err_t __wrap_claw_agent_skill_publish(const char *skill_id)
{
    assert(__wrap_claw_agent_skill_id_is_valid(skill_id));
    atomic_fetch_add(&claw_agent_double.skill_changes, 1);
    return atomic_load(&claw_agent_double.skill_result);
}

esp_err_t __wrap_claw_agent_skill_remove(const char *skill_id)
{
    assert(__wrap_claw_agent_skill_id_is_valid(skill_id));
    atomic_fetch_add(&claw_agent_double.skill_changes, 1);
    return atomic_load(&claw_agent_double.skill_result);
}

esp_err_t __wrap_claw_agent_try_get_active_subagents(size_t *out_count)
{
    if (!out_count) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = atomic_load(&claw_agent_double.active_subagents);
    return ESP_OK;
}
