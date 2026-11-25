/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Rust FFI and IM/router doubles drive production stream ownership and Lua bindings.
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "app_bridges.h"
#include "agent_host_mailbox.h"
#include "agent_host_console.h"
#include "esp_console.h"
#include "lua_module_agent.h"
#include "claw_lua_value.h"
#include "claw_paths.h"
#include "claw_im_session.h"

static const char *roots[CLAW_PATH_ROOT_MAX];
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src);
    if (size) {
        size_t copy = n < size ? n : size - 1;
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return n;
}

typedef struct queued_t {
    claw_agent_event_t event;
    struct queued_t *next;
} queued_t;
typedef struct {
    uint32_t id;
    bool live, open;
    queued_t *head, *tail;
} mock_session_t;
static mock_session_t sessions[64];
static pthread_mutex_t mock_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t next_id = UINT32_MAX - 100;
static atomic_uint submits, interrupts, responses, frees, allocated, serial, interrupt_order, submit_order;
static atomic_bool fail_submit, hold_close, hold_submit, submit_held;
static atomic_uint receive_failure_id;
static atomic_uint terminal_failure_id;
static atomic_bool hold_input, input_cancelled;
static atomic_uint input_done;
static esp_err_t input_result;
static uint64_t input_token;
static void input_complete(esp_err_t result, void *ctx)
{
    (void)ctx;
    input_result = result;
    atomic_fetch_add(&input_done, 1);
}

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
    for (size_t i = 0; i < 64; ++i) {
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

static void emit(uint32_t id, claw_agent_event_kind_t kind, uint32_t value, const char *text)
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
    pthread_mutex_lock(&mock_lock);
    enqueue(find(id), &event);
    pthread_mutex_unlock(&mock_lock);
}

esp_err_t claw_agent_session_create(claw_agent_session_persistence_t persistence, uint32_t *out)
{
    if (persistence > CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL) {
        return ESP_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&mock_lock);
    for (size_t i = 0; i < 64; ++i) {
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
    for (size_t i = 0; i < 64; ++i) {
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

static const claw_execution_context_t host = {.source = CLAW_EXECUTION_CONSOLE, .principal = "test"};
static const claw_execution_context_t model = {.source = CLAW_EXECUTION_MODEL, .principal = "root", .session_id = 7};
static agent_host_handle_t service;
static atomic_uint observed, outputs, errors, closes, turns, pending, responded, deleted;
static atomic_bool callback_entered, callback_blocked, delete_in_callback;
static atomic_uint reject_outputs;
static char output_routes[8][96], output_texts[8][32];
static esp_err_t observe(const agent_host_event_t *e, void *ctx)
{
    (void)ctx;
    // Reentry must never wait on a service lock held by this callback.
    size_t count;
    esp_err_t list = agent_host_session_list(service, &host, NULL, 0, &count);
    assert(list == ESP_OK || list == ESP_ERR_INVALID_SIZE || list == ESP_ERR_INVALID_STATE);
    assert(agent_host_stop(service, 0) == ESP_ERR_INVALID_STATE);
    if (e->kind == AGENT_HOST_RESPONDED) {
        atomic_fetch_add(&responded, 1);
    } else if (e->kind == AGENT_HOST_DELETED) {
        atomic_fetch_add(&deleted, 1);
    } else {
        switch (e->event->kind) {
        case CLAW_AGENT_EVENT_KIND_TURN_STARTED: {
            agent_host_reply_route_t *route = malloc(sizeof(*route));
            assert(route);
            assert(agent_host_get_route(service, e->session_id, e->turn_id, route) == ESP_OK);
            assert(!strcmp(route->correlation_id, e->route->correlation_id));
            free(route);
            atomic_fetch_add(&turns, 1);
            break;
        }
        case CLAW_AGENT_EVENT_KIND_OUTPUT_END: {
            if (atomic_load(&reject_outputs)) {
                atomic_fetch_sub(&reject_outputs, 1);
                return ESP_ERR_NOT_FINISHED;
            }
            unsigned n = atomic_load(&outputs);
            assert(n < 8);
            strcpy(output_routes[n], e->route->correlation_id);
            strcpy(output_texts[n], e->text);
            atomic_fetch_add(&outputs, 1);
            if (atomic_exchange(&delete_in_callback, false)) {
                assert(agent_host_session_delete(service, &host, e->session_id) == ESP_OK);
            }
            break;
        }
        case CLAW_AGENT_EVENT_KIND_ERROR:
            atomic_fetch_add(&errors, 1);
            break;
        case CLAW_AGENT_EVENT_KIND_CLOSED:
            atomic_fetch_add(&closes, 1);
            break;
        case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
            assert(agent_host_session_respond(service, &host, e->session_id, e->request_id, "early") ==
                   ESP_ERR_INVALID_STATE);
            atomic_store(&callback_entered, true);
            while (atomic_load(&callback_blocked)) {
                usleep(1000);
            }
            atomic_fetch_add(&pending, 1);
            break;
        case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
        case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
            assert(false);
            break;
        default:
            break;
        }
    }
    atomic_fetch_add(&observed, 1);
    return ESP_OK;
}

static atomic_uint observed_ends;
static bool count_ends(const agent_host_event_t *e, void *ctx)
{
    (void)ctx;
    if (e->kind == AGENT_HOST_STREAM && e->event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END) {
        atomic_fetch_add(&observed_ends, 1);
    }
    return false;
}

static void check_observer_table(void)
{
    for (uintptr_t i = 1; i <= AGENT_HOST_MAX_OBSERVERS; ++i) {
        assert(agent_host_add_observer(service, count_ends, (void *)i) == ESP_OK);
    }
    assert(agent_host_add_observer(service, count_ends, NULL) == ESP_ERR_NO_MEM);
    for (uintptr_t i = 1; i <= AGENT_HOST_MAX_OBSERVERS; ++i) {
        assert(agent_host_remove_observer(service, count_ends, (void *)i) == ESP_OK);
    }
    assert(agent_host_remove_observer(service, count_ends, NULL) == ESP_ERR_NOT_FOUND);
    assert(agent_host_add_observer(service, count_ends, NULL) == ESP_OK);
}

static void wait_counter(atomic_uint *counter, unsigned expected)
{
    for (unsigned i = 0; i < 3000 && atomic_load(counter) < expected; ++i) {
        usleep(1000);
    }
    assert(atomic_load(counter) >= expected);
}

static uint32_t new_session(const claw_execution_context_t *ctx)
{
    uint32_t id;
    assert(agent_host_session_create(service, ctx, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &id) == ESP_OK);
    assert(agent_host_session_open(service, ctx, id) == ESP_OK);
    return id;
}

static void complete(uint32_t id, uint32_t turn, const char *text)
{
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, turn, NULL);
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, text);
    atomic_store(&reject_outputs, 2);
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, turn, NULL);
}

static char *run(claw_lua_runtime_handle_t runtime, const char *code, const claw_execution_context_t *ctx,
                 claw_lua_job_status_t expected)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, ctx, id) == ESP_OK);
    claw_lua_job_snapshot_t result = {0};
    assert(claw_lua_runtime_wait(runtime, id, ctx, 5000, &result) == ESP_OK);
    if (result.status != expected) {
        fprintf(stderr, "unexpected %s\n", result.json);
    }
    assert(result.status == expected);
    char *json = result.json;
    result.json = NULL;
    claw_lua_runtime_snapshot_free(&result);
    return json;
}

// The production application bridge must maintain IM pending state before publication.
static atomic_uint bridge_outputs, bridge_requests, bridge_cleared, bridge_closed, bridge_deleted;
static atomic_bool im_pending, fail_publish;
static atomic_uint delivery_updates;
static app_bridges_t test_bridges;
esp_err_t claw_app_service_send_command(claw_app_service_handle_t handle, const claw_app_command_source_t *source,
                                        const char *app_id, const char *command, const char *payload,
                                        claw_app_command_id_t receipt)
{
    assert(handle == (claw_app_service_handle_t)&test_bridges);
    assert(source->host->source == CLAW_EXECUTION_ROUTER && !source->instance);
    assert(!strcmp(source->rule, "agent-to-ui") && !strcmp(app_id, "panel"));
    assert(!strcmp(command, "show") && !strcmp(payload, "{}"));
    strcpy(receipt, "1234567890abcdef");
    return ESP_OK;
}

static void check_app_command_bridge(void)
{
    const claw_execution_context_t host = {.source = CLAW_EXECUTION_ROUTER};
    app_bridges_t bridges = {.apps = (claw_app_service_handle_t) &test_bridges};
    claw_router_command_id_t receipt;
    assert(app_bridges_app_command(&bridges, &host, "agent-to-ui", "panel", "show", "{}", receipt) == ESP_OK);
    assert(!strcmp(receipt, "1234567890abcdef"));
}

esp_err_t claw_im_host_record_delivery(claw_im_host_handle_t h, uint32_t session_id, uint32_t request_id, bool processed)
{
    (void)h;
    (void)request_id;
    assert(session_id == 7 && processed);
    atomic_fetch_add(&delivery_updates, 1);
    return ESP_OK;
}

esp_err_t claw_scheduler_service_complete_event(claw_scheduler_service_handle_t h, const char *id, esp_err_t result)
{
    (void)h;
    (void)id;
    (void)result;
    assert(false);
    return ESP_FAIL;
}

esp_err_t claw_scheduler_service_handle_time_sync(claw_scheduler_service_handle_t h)
{
    (void)h;
    assert(false);
    return ESP_FAIL;
}

claw_im_gateway_handle_t claw_im_host_get_gateway(claw_im_host_handle_t h)
{
    (void)h;
    return NULL;
}

esp_err_t claw_im_gateway_try_send_message_async(claw_im_gateway_handle_t h, const claw_im_gateway_message_t *message,
                                                 claw_im_gateway_send_complete_fn complete, void *ctx)
{
    (void)h;
    (void)message;
    (void)complete;
    (void)ctx;
    assert(false);
    return ESP_FAIL;
}

static void check_result_authority(void)
{
    claw_event_t *e = calloc(1, sizeof(*e));
    claw_event_router_result_t *r = calloc(1, sizeof(*r));
    assert(e && r);
    strcpy(e->source, "agent"); strcpy(e->event_type, "out_message"); e->session_id = 7;
    r->action_count = 1; r->route = CLAW_EVENT_ROUTER_PROCESSED;
    claw_execution_context_t ctx = {.source = CLAW_EXECUTION_MODEL, .principal = APP_ROUTER_AGENT_PRINCIPAL, .session_id = 7};
    app_bridges_on_result(e, r, &ctx, &test_bridges);
    assert(!atomic_load(&delivery_updates));
    ctx.source = CLAW_EXECUTION_ROUTER;
    ctx.session_id = 8;
    app_bridges_on_result(e, r, &ctx, &test_bridges);
    ctx.session_id = 7; ctx.event_hops = 1;
    app_bridges_on_result(e, r, &ctx, &test_bridges);
    ctx.event_hops = 0; ctx.principal = "native-event-ingress";
    app_bridges_on_result(e, r, &ctx, &test_bridges);
    assert(!atomic_load(&delivery_updates));
    ctx.principal = APP_ROUTER_AGENT_PRINCIPAL;
    app_bridges_on_result(e, r, &ctx, &test_bridges);
    assert(atomic_load(&delivery_updates) == 1);
    free(e); free(r);
}

claw_im_session_handle_t claw_im_host_get_session(claw_im_host_handle_t h)
{
    (void)h;
    return (void *)1;
}

void claw_im_catalog_notify(claw_im_catalog_handle_t h)
{
    (void)h;
}

esp_err_t claw_im_session_note_input_request(claw_im_session_handle_t h, const char *channel, const char *chat,
                                             uint32_t id, uint32_t request)
{
    assert(h);
    assert(!strcmp(channel, "web") && !strcmp(chat, "chat-A") && id && request);
    atomic_store(&im_pending, true);
    return ESP_OK;
}

esp_err_t claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t id, uint32_t request)
{
    assert(h);
    assert(id && request);
    atomic_store(&im_pending, false);
    atomic_fetch_add(&bridge_cleared, 1);
    return ESP_OK;
}

esp_err_t claw_im_session_clear_session_input(claw_im_session_handle_t h, uint32_t id)
{
    assert(h);
    assert(id);
    atomic_store(&im_pending, false);
    return ESP_OK;
}

esp_err_t claw_im_session_mark_closed(claw_im_session_handle_t h, uint32_t id)
{
    assert(h);
    assert(id);
    atomic_fetch_add(&bridge_closed, 1);
    return ESP_OK;
}

esp_err_t claw_im_session_forget(claw_im_session_handle_t h, uint32_t id)
{
    assert(h);
    assert(id);
    atomic_fetch_add(&bridge_deleted, 1);
    return ESP_OK;
}

esp_err_t claw_event_router_publish_native(claw_event_router_handle_t h, const claw_event_t *e, const char *principal)
{
    (void)h;
    assert(principal && !strcmp(principal, APP_ROUTER_AGENT_PRINCIPAL));
    assert(!strcmp(e->source, "agent"));
    assert(e->session_id);
    assert(e->payload_json);
    if (!strcmp(e->content_type, "input_request")) {
        assert(atomic_load(&im_pending));
        assert(strstr(e->text, "lua_exec"));
        atomic_fetch_add(&bridge_requests, 1);
        return atomic_load(&fail_publish) ? ESP_FAIL : ESP_OK;
    }
    if (!strcmp(e->content_type, "text")) {
        assert(!strcmp(e->text, "hello"));
        atomic_fetch_add(&bridge_outputs, 1);
    }
    return ESP_OK;
}

typedef struct {
    atomic_uint count;
    esp_err_t result;
    agent_host_reply_route_t route;
} route_result_t;
static route_result_t resolved[33];
static void resolved_route(esp_err_t result, const agent_host_reply_route_t *route, void *ctx)
{
    route_result_t *out = ctx;
    assert(agent_host_stop(service, 0) == ESP_ERR_INVALID_STATE);
    out->result = result;
    if (result == ESP_OK) {
        assert(route);
        out->route = *route;
    } else {
        assert(!route);
    }
    atomic_fetch_add(&out->count, 1);
}

// Test driver may wait; the production resolver must never wait on this lock.
static esp_err_t resolve_route(agent_host_handle_t h, uint32_t id, uint32_t turn,
                               claw_agent_route_cb_t callback, void *ctx)
{
    for (unsigned i = 0; i < 5000; i++) {
        esp_err_t err = agent_host_resolve_route(h, id, turn, callback, ctx);
        if (err != ESP_ERR_NOT_FINISHED) {
            return err;
        }
        usleep(1000);
    }
    return ESP_ERR_TIMEOUT;
}

typedef struct {
    agent_host_handle_t service;
    uint32_t id;
} submit_probe_t;
static void *blocked_submit(void *ctx)
{
    submit_probe_t *probe = ctx;
    assert(agent_host_session_submit(probe->service, &host, probe->id, "held") == ESP_OK);
    return NULL;
}

static void test_nonblocking_resolver(void)
{
    submit_probe_t probe = {0};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.max_sessions = 1;
    config.max_streams = 1;
    assert(agent_host_create(&config, &probe.service) == ESP_OK);
    assert(agent_host_session_create(probe.service, &host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL,
                                     &probe.id) == ESP_OK);
    assert(agent_host_session_open(probe.service, &host, probe.id) == ESP_OK);
    atomic_store(&hold_submit, true);
    pthread_t thread;
    assert(pthread_create(&thread, NULL, blocked_submit, &probe) == 0);
    while (!atomic_load(&submit_held)) {
        usleep(1000);
    }
    assert(agent_host_resolve_route(probe.service, probe.id, 1, resolved_route, &resolved[32]) ==
           ESP_ERR_NOT_FINISHED);
    assert(!atomic_load(&resolved[32].count));
    agent_host_activity_t busy = {.active_turns = 7};
    assert(agent_host_try_get_activity(probe.service, &busy) == ESP_ERR_NOT_FINISHED && busy.active_turns == 7);
    atomic_store(&hold_submit, false);
    pthread_join(thread, NULL);
    assert(agent_host_stop(probe.service, 3000) == ESP_OK);
    assert(agent_host_delete(probe.service) == ESP_OK);
    assert(claw_agent_session_delete(probe.id) == ESP_OK);
}

static bool console_observer(const agent_host_event_t *view, void *ctx)
{
    return agent_host_mailbox_observe(ctx, view, NULL);
}

// Stands in for the IM host observer: IM state follows Sessions the CLI did not claim.
#define CONSOLE_MAX_COMMANDS 8
static esp_console_cmd_t console_commands[CONSOLE_MAX_COMMANDS];
static size_t console_command_count;
esp_err_t esp_console_cmd_register(const esp_console_cmd_t *command)
{
    assert(console_command_count < CONSOLE_MAX_COMMANDS);
    console_commands[console_command_count++] = *command;
    return ESP_OK;
}

static int run_command(int argc, char **argv)
{
    for (size_t i = 0; i < console_command_count; ++i) {
        if (!strcmp(console_commands[i].command, argv[0])) {
            return console_commands[i].func_w_context(console_commands[i].context, argc, argv);
        }
    }
    assert(!"unknown console command");
    return -1;
}

esp_err_t claw_agent_skills_reload(void)
{
    return ESP_OK;
}

esp_err_t claw_agent_skills_list(char *buffer, size_t size)
{
    snprintf(buffer, size, "demo");
    return ESP_OK;
}

esp_err_t claw_agent_skills_catalog(char *buffer, size_t size)
{
    return claw_agent_skills_list(buffer, size);
}

esp_err_t claw_agent_skill_document(const char *skill_id, char *buffer, size_t size)
{
    (void)buffer;
    (void)size;
    return strcmp(skill_id, "demo") ? ESP_ERR_NOT_FOUND : ESP_OK;
}

// Console commands carry their handle; the console observer claims only its own Sessions.
static void check_agent_console(agent_host_handle_t agent)
{
    agent_host_console_handle_t console;
    assert(agent_host_console_create(NULL, &console) == ESP_ERR_INVALID_ARG);
    assert(agent_host_console_create(agent, &console) == ESP_OK);
    assert(agent_host_console_register_commands(console) == ESP_OK && console_command_count == 5);
    assert(run_command(1, (char *[]) {"session"}) == 0);
    assert(run_command(1, (char *[]) {"ask"}) == 1);
    assert(run_command(1, (char *[]) {"ask_once"}) == 1);
    assert(run_command(2, (char *[]) {
        "respond", "yes"
    }) == 1);
    assert(run_command(2, (char *[]) {
        "session", "0"
    }) == 1);
    assert(run_command(2, (char *[]) {
        "session", "999"
    }) == 1);
    assert(run_command(1, (char *[]) {"skill"}) == 1);
    assert(run_command(2, (char *[]) {
        "skill", "bogus"
    }) == 1);
    assert(run_command(2, (char *[]) {
        "skill", "load"
    }) == 1);
    assert(run_command(2, (char *[]) {
        "skill", "list"
    }) == 0);
    assert(run_command(3, (char *[]) {
        "skill", "load", "demo"
    }) == 0);
    assert(run_command(3, (char *[]) {
        "skill", "load", "missing"
    }) == 1);
    assert(run_command(2, (char *[]) {
        "skill", "reload"
    }) == 0);
    assert(run_command(2, (char *[]) {
        "session", "new"
    }) == 0);
    // Switching succeeds only after the console mailbox observed CLOSED for the previous Session.
    assert(run_command(2, (char *[]) {
        "session", "new"
    }) == 0);
    assert(agent_host_console_delete(console) == ESP_OK);
}

static bool im_observer(const agent_host_event_t *view, void *ctx)
{
    (void)ctx;
    if (view->kind == AGENT_HOST_RESPONDED) {
        (void)claw_im_session_clear_input_request(claw_im_host_get_session(NULL), view->session_id, view->request_id);
    } else if (view->kind == AGENT_HOST_DELETED) {
        (void)claw_im_session_forget(claw_im_host_get_session(NULL), view->session_id);
    } else if (view->event->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED) {
        (void)claw_im_session_clear_session_input(claw_im_host_get_session(NULL), view->session_id);
    } else if (view->event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        (void)claw_im_session_mark_closed(claw_im_host_get_session(NULL), view->session_id);
    }
    return false;
}

static void check_console_mailbox_limits(agent_host_mailbox_handle_t mailbox)
{
    for (uint32_t i = 1; i <= 32; ++i) {
        assert(agent_host_mailbox_track(mailbox, i) == ESP_OK);
    }
    assert(agent_host_mailbox_track(mailbox, 33) == ESP_ERR_NO_MEM);
    for (uint32_t i = 2; i <= 32; ++i) {
        agent_host_mailbox_forget(mailbox, i);
    }
    assert(agent_host_mailbox_prepare_open(mailbox, 1) == ESP_OK);
    agent_host_mailbox_open_failed(mailbox, 1);
    assert(agent_host_mailbox_prepare_open(mailbox, 1) == ESP_OK);
    claw_agent_event_t raw = {.kind = CLAW_AGENT_EVENT_KIND_OUTPUT_END};
    char *large = malloc(128 * 1024);
    assert(large);
    memset(large, 'x', 128 * 1024 - 1);
    large[128 * 1024 - 1] = 0;
    agent_host_event_t view = {
        .kind = AGENT_HOST_STREAM, .session_id = 1, .event = &raw, .text = large, .turn_id = 3
    };
    esp_err_t error = ESP_OK;
    assert(agent_host_mailbox_observe(mailbox, &view, &error) && error == ESP_OK);
    // Copy survives producer mutation/free; budget failure is explicit and sticky.
    large[0] = 'y';
    view.text = "overflow";
    assert(agent_host_mailbox_observe(mailbox, &view, &error) && error == ESP_ERR_INVALID_SIZE);
    free(large);
    agent_host_mailbox_event_t result = {0};
    assert(agent_host_mailbox_receive(mailbox, 1, 0, &result) == ESP_ERR_INVALID_SIZE && !result.text);
    assert(agent_host_mailbox_wait_closed(mailbox, 1, 1) == ESP_ERR_TIMEOUT);
    raw.kind = CLAW_AGENT_EVENT_KIND_CLOSED;
    assert(agent_host_mailbox_observe(mailbox, &view, &error));
    assert(agent_host_mailbox_wait_closed(mailbox, 1, 0) == ESP_OK);
    assert(agent_host_mailbox_prepare_open(mailbox, 1) == ESP_OK);
    raw.kind = CLAW_AGENT_EVENT_KIND_TOOL_CALL;
    raw.data.tool_call.name = "tool";
    for (unsigned i = 0; i < 16; ++i) {
        assert(agent_host_mailbox_observe(mailbox, &view, &error) && error == ESP_OK);
    }
    assert(agent_host_mailbox_observe(mailbox, &view, &error) && error == ESP_ERR_NO_MEM);
    assert(agent_host_mailbox_receive(mailbox, 1, 0, &result) == ESP_ERR_NO_MEM);
    agent_host_mailbox_forget(mailbox, 1);
    assert(!agent_host_mailbox_observe(mailbox, &view, &error));
}

static esp_err_t async_input(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id)
{
    const agent_host_input_control_t control = {.complete = input_complete};
    esp_err_t err;
    do {
        err = agent_host_session_input_async(h, ctx, id, 0, "async", &control);
        if (err == ESP_ERR_NOT_FINISHED) {
            usleep(1000);
        }
    } while (err == ESP_ERR_NOT_FINISHED);
    return err;
}

static void test_async_admission(void)
{
    agent_host_handle_t h;
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.max_pending_inputs = 1;
    assert(agent_host_create(&config, &h) == ESP_OK);
    uint32_t id;
    assert(agent_host_session_create(h, &host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &id) == ESP_OK);
    assert(agent_host_session_open(h, &host, id) == ESP_OK);
    claw_execution_context_t ctx = host;
    ctx.channel = "test";
    ctx.chat_id = "async-chat";
    ctx.correlation_id = "async-route";
    atomic_store(&fail_submit, true);
    assert(async_input(h, &ctx, id) == ESP_FAIL);
    assert(!atomic_load(&input_done));
    atomic_store(&fail_submit, false);
    atomic_store(&hold_input, true);
    assert(async_input(h, &ctx, id) == ESP_OK);
    assert(agent_host_session_submit(h, &ctx, id, "cannot overtake") == ESP_ERR_NOT_FINISHED);
    const agent_host_input_control_t pending_control = {.complete = input_complete};
    assert(agent_host_session_input_async(h, &ctx, id, 0, "also cannot overtake", &pending_control) ==
           ESP_ERR_NOT_FINISHED);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    usleep(20000);
    assert(!atomic_load(&input_done));
    agent_host_reply_route_t *route = calloc(1, sizeof(*route));
    assert(route && agent_host_get_route(h, id, 1, route) != ESP_OK);
    atomic_store(&hold_input, false);
    wait_counter(&input_done, 1);
    assert(input_result == ESP_OK);
    esp_err_t err = ESP_FAIL;
    for (unsigned i = 0; i < 3000 && err != ESP_OK; i++) {
        err = agent_host_get_route(h, id, 1, route);
        usleep(1000);
    }
    assert(err == ESP_OK && !strcmp(route->correlation_id, "async-route"));
    free(route);
    atomic_store(&hold_input, true);
    assert(async_input(h, &ctx, id) == ESP_OK);
    assert(agent_host_stop(h, 20) == ESP_ERR_TIMEOUT);
    assert(agent_host_delete(h) == ESP_ERR_INVALID_STATE);
    atomic_store(&hold_input, false);
    wait_counter(&input_done, 2);
    assert(input_result == ESP_ERR_INVALID_STATE);
    assert(agent_host_stop(h, 3000) == ESP_OK);
    assert(agent_host_delete(h) == ESP_OK);
}

typedef struct {
    agent_host_handle_t h;
    uint32_t id;
    bool delete_after_submit;
    atomic_bool cancel;
    atomic_uint submitted, completed, checked, started, closed;
    esp_err_t result;
} reentry_probe_t;
static bool reentry_cancelled(void *ctx)
{
    reentry_probe_t *probe = ctx;
    size_t count;
    esp_err_t err = agent_host_session_list(probe->h, &host, NULL, 0, &count);
    assert(err == ESP_OK || err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_INVALID_STATE);
    assert(agent_host_stop(probe->h, 0) == ESP_ERR_INVALID_STATE);
    atomic_fetch_add(&probe->checked, 1);
    return atomic_load(&probe->cancel);
}

static void reentry_complete(esp_err_t result, void *ctx)
{
    reentry_probe_t *probe = ctx;
    probe->result = result;
    atomic_fetch_add(&probe->completed, 1);
}

static esp_err_t reentry_event(const agent_host_event_t *event, void *ctx)
{
    reentry_probe_t *probe = ctx;
    if (event->kind != AGENT_HOST_STREAM) {
        return ESP_OK;
    }
    if (event->event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        assert(atomic_load(&probe->completed) == 1);
        atomic_fetch_add(&probe->closed, 1);
        return ESP_OK;
    }
    if (event->event->kind != CLAW_AGENT_EVENT_KIND_TURN_STARTED) {
        return ESP_OK;
    }
    if (event->turn_id == 1) {
        const agent_host_input_control_t control = {.stop_requested = reentry_cancelled, .stop_ctx = probe,
                                                    .complete = reentry_complete, .complete_ctx = probe
                                                   };
        assert(agent_host_session_input_async(probe->h, &host, probe->id, 0, "reentrant", &control) == ESP_OK);
        if (probe->delete_after_submit) {
            assert(agent_host_session_delete(probe->h, &host, probe->id) == ESP_OK);
        } else {
            emit(probe->id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 2, NULL);
        }
        atomic_fetch_add(&probe->submitted, 1);
    } else {
        assert(event->turn_id == 2 && atomic_load(&probe->completed) == 1);
        assert(probe->result == ESP_OK);
        atomic_fetch_add(&probe->started, 1);
    }
    return ESP_OK;
}

static void test_reentrant_admission(bool deleting)
{
    reentry_probe_t probe = {.delete_after_submit = deleting};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.max_pending_inputs = 1;
    config.on_event = reentry_event;
    config.user_ctx = &probe;
    assert(agent_host_create(&config, &probe.h) == ESP_OK);
    assert(agent_host_session_create(probe.h, &host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &probe.id) == ESP_OK);
    assert(agent_host_session_open(probe.h, &host, probe.id) == ESP_OK);
    atomic_store(&hold_input, true);
    assert(agent_host_session_submit(probe.h, &host, probe.id, "first") == ESP_OK);
    emit(probe.id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    wait_counter(&probe.submitted, 1);
    wait_counter(&probe.checked, 1);
    usleep(20000);
    assert(!atomic_load(&probe.completed) && !atomic_load(&probe.started) && !atomic_load(&probe.closed));
    if (deleting) {
        assert(agent_host_stop(probe.h, 20) == ESP_ERR_TIMEOUT);
        assert(agent_host_delete(probe.h) == ESP_ERR_INVALID_STATE);
    }
    atomic_store(&hold_input, false);
    wait_counter(&probe.completed, 1);
    if (deleting) {
        assert(probe.result == ESP_ERR_INVALID_STATE);
        wait_counter(&probe.closed, 1);
    } else {
        wait_counter(&probe.started, 1);
        const agent_host_input_control_t control = {.stop_requested = reentry_cancelled, .stop_ctx = &probe,
                                                    .complete = reentry_complete, .complete_ctx = &probe
                                                   };
        atomic_store(&probe.cancel, true);
        uint64_t before = input_token;
        assert(agent_host_session_input_async(probe.h, &host, probe.id, 0, "cancelled", &control) == ESP_ERR_INVALID_STATE);
        assert(input_token == before && atomic_load(&probe.completed) == 1);
    }
    assert(agent_host_stop(probe.h, 3000) == ESP_OK);
    assert(agent_host_delete(probe.h) == ESP_OK);
}

static esp_err_t closed_reentry(const agent_host_event_t *event, void *ctx)
{
    reentry_probe_t *probe = ctx;
    if (event->kind != AGENT_HOST_STREAM) {
        return ESP_OK;
    }
    if (event->event->kind == CLAW_AGENT_EVENT_KIND_ERROR || event->event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        const agent_host_input_control_t control = {.complete = reentry_complete, .complete_ctx = probe};
        assert(agent_host_session_input_async(probe->h, &host, probe->id, 0, "closed", &control) == ESP_ERR_INVALID_STATE);
        if (event->event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
            atomic_fetch_add(&probe->closed, 1);
        }
    }
    return ESP_OK;
}

static void test_terminal_stream_reentry(void)
{
    reentry_probe_t probe = {0};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.on_event = closed_reentry;
    config.user_ctx = &probe;
    assert(agent_host_create(&config, &probe.h) == ESP_OK);
    assert(agent_host_session_create(probe.h, &host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &probe.id) == ESP_OK);
    assert(agent_host_session_open(probe.h, &host, probe.id) == ESP_OK);
    uint64_t before = input_token;
    atomic_store(&terminal_failure_id, probe.id);
    wait_counter(&probe.closed, 1);
    assert(input_token == before && !atomic_load(&probe.completed));
    assert(agent_host_stop(probe.h, 3000) == ESP_OK);
    assert(agent_host_delete(probe.h) == ESP_OK);
}

static agent_host_activity_t wait_activity(agent_host_handle_t handle, size_t active, size_t waiting,
                                           agent_host_turn_result_t result)
{
    agent_host_activity_t activity;
    for (unsigned i = 0; i < 3000; ++i) {
        if (agent_host_try_get_activity(handle, &activity) == ESP_OK &&
                activity.active_turns == active && activity.waiting_turns == waiting &&
                activity.last_result == result) {
            return activity;
        }
        usleep(1000);
    }
    assert(false && "Agent activity did not match");
    return (agent_host_activity_t) {
        0
    };
}

static esp_err_t observe_activity_output(const agent_host_event_t *event, void *ctx)
{
    atomic_uint *output_count = ctx;
    if (event->kind == AGENT_HOST_STREAM && event->event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END) {
        atomic_fetch_add(output_count, 1);
    }
    return ESP_OK;
}

static void test_activity_snapshot(void)
{
    agent_host_handle_t handle;
    atomic_uint output_count = 0;
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.on_event = observe_activity_output;
    config.user_ctx = &output_count;
    assert(agent_host_create(&config, &handle) == ESP_OK);
    uint32_t first, second;
    assert(agent_host_session_create(handle, &host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &first) == ESP_OK);
    assert(agent_host_session_create(handle, &host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &second) == ESP_OK);
    assert(agent_host_session_open(handle, &host, first) == ESP_OK);
    assert(agent_host_session_open(handle, &host, second) == ESP_OK);
    assert(wait_activity(handle, 0, 0, AGENT_HOST_TURN_NONE).completion_seq == 0);

    emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    emit(first, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "intermediate");
    emit(first, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    wait_counter(&output_count, 1);
    assert(wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE).completion_seq == 0);
    emit(first, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 9, NULL);
    wait_activity(handle, 1, 1, AGENT_HOST_TURN_NONE);
    emit(second, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    emit(second, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
    wait_activity(handle, 2, 1, AGENT_HOST_TURN_NONE);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; i < 100 && err == ESP_ERR_INVALID_STATE; ++i) {
        err = agent_host_session_respond(handle, &host, first, 9, "approve");
        if (err == ESP_ERR_INVALID_STATE) {
            usleep(1000);
        }
    }
    assert(err == ESP_OK);
    wait_activity(handle, 2, 0, AGENT_HOST_TURN_NONE);
    emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 1, NULL);
    assert(wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE).completion_seq == 0);
    emit(second, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 1, NULL);
    agent_host_activity_t completed = wait_activity(handle, 0, 0, AGENT_HOST_TURN_SUCCEEDED);
    assert(completed.completion_seq == 1 && completed.completed_at_us > 0);

    emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 2, NULL);
    emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 2, NULL);
    assert(wait_activity(handle, 0, 0, AGENT_HOST_TURN_NONE).completion_seq == 1);

    const struct {
        claw_agent_event_kind_t event;
        agent_host_turn_result_t result;
    } endings[] = {
        {CLAW_AGENT_EVENT_KIND_ERROR, AGENT_HOST_TURN_FAILED},
        {CLAW_AGENT_EVENT_KIND_CANCELLED, AGENT_HOST_TURN_CANCELLED},
        {CLAW_AGENT_EVENT_KIND_INTERRUPTED, AGENT_HOST_TURN_INTERRUPTED},
    };
    for (unsigned i = 0; i < sizeof(endings) / sizeof(endings[0]); ++i) {
        uint32_t turn = 3 + i;
        emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, turn, NULL);
        emit(first, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
        emit(first, endings[i].event, 0, "model failed");
        emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, turn, NULL);
        agent_host_activity_t outcome = wait_activity(handle, 0, 0, endings[i].result);
        assert(outcome.completion_seq == 2 + i && outcome.completed_at_us >= completed.completed_at_us);
    }

    emit(second, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 2, NULL);
    emit(second, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
    wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE);
    atomic_store(&hold_close, true);
    assert(agent_host_session_close(handle, &host, second) == ESP_OK);
    atomic_store(&hold_close, false);
    // Shutdown can emit TURN_ENDED without a separate CANCELLED event.
    emit(second, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 2, NULL);
    emit(second, CLAW_AGENT_EVENT_KIND_CLOSED, 0, NULL);
    assert(wait_activity(handle, 0, 0, AGENT_HOST_TURN_CANCELLED).completion_seq == 5);
    assert(agent_host_stop(handle, 3000) == ESP_OK);
    assert(agent_host_delete(handle) == ESP_OK);
    assert(claw_agent_session_delete(first) == ESP_OK);
    assert(claw_agent_session_delete(second) == ESP_OK);
    // Keep the main fixture's response counters independent of this fixture.
    atomic_fetch_sub(&responses, 1);
}

int main(int argc, char **argv)
{
    check_app_command_bridge();
    check_result_authority();
    assert(argc == 2);
    test_async_admission();
    test_reentrant_admission(false);
    test_reentrant_admission(true);
    test_terminal_stream_reentry();
    test_nonblocking_resolver();
    test_activity_snapshot();
    agent_host_config_t limits = AGENT_HOST_DEFAULT_CONFIG();
    limits.max_output_bytes = 0;
    assert(agent_host_create(&limits, &service) == ESP_ERR_INVALID_ARG && !service);
    limits.on_event = observe;
    limits.max_sessions = 16;
    limits.max_streams = 4;
    limits.max_pending_inputs = 2;
    limits.max_output_bytes = 16;
    assert(agent_host_create(&limits, &service) == ESP_OK);
    check_observer_table();
    uint32_t external;
    assert(claw_agent_session_create(CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &external) == ESP_OK);
    assert(claw_agent_session_open(external) == ESP_OK);
    assert(agent_host_session_open(service, &host, external) == ESP_ERR_INVALID_STATE);
    uint32_t id = new_session(&host);
    for (unsigned i = 0; i < 32; i++) {
        assert(resolve_route(service, id, 10000, resolved_route, &resolved[i]) == ESP_OK);
    }
    assert(resolve_route(service, id, 10000, resolved_route, &resolved[32]) == ESP_ERR_NO_MEM);
    for (unsigned i = 0; i < 32; i++) {
        wait_counter(&resolved[i].count, 1);
        assert(resolved[i].result == ESP_ERR_TIMEOUT);
        atomic_store(&resolved[i].count, 0);
    }
    assert(!atomic_load(&resolved[32].count));
    claw_execution_context_t a = host;
    a.channel = "web";
    a.chat_id = "chat-A";
    a.correlation_id = "A";
    a.request_id = 101;
    claw_execution_context_t b = a;
    b.chat_id = "chat-B";
    b.correlation_id = "B";
    b.request_id = 202;
    assert(agent_host_session_input(service, &a, id, 0, "one") == ESP_OK);
    assert(atomic_load(&interrupt_order) < atomic_load(&submit_order));
    atomic_store(&fail_submit, true);
    assert(agent_host_session_submit(service, &b, id, "rejected") == ESP_FAIL);
    atomic_store(&fail_submit, false);
    assert(agent_host_session_submit(service, &b, id, "two") == ESP_OK);
    unsigned count = atomic_load(&submits);
    assert(agent_host_session_submit(service, &a, id, "full") == ESP_ERR_NO_MEM);
    assert(atomic_load(&submits) == count);
    assert(resolve_route(service, id, 1, resolved_route, &resolved[0]) == ESP_OK);
    assert(!atomic_load(&resolved[0].count));
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    emit(id, CLAW_AGENT_EVENT_KIND_REASONING_DELTA, 0, "private");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "he");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "llo");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 1, NULL);
    wait_counter(&outputs, 1);
    assert(!strcmp(output_texts[0], "hello") && !strcmp(output_routes[0], "A"));
    wait_counter(&resolved[0].count, 1);
    assert(resolved[0].result == ESP_OK && resolved[0].route.request_id == 101 &&
           !strcmp(resolved[0].route.correlation_id, "A"));
    complete(id, 2, "next");
    wait_counter(&outputs, 2);
    assert(!strcmp(output_routes[1], "B"));
    // A's background completion must retain A even after B has become the latest chat.
    claw_agent_event_t background = {
        .kind = CLAW_AGENT_EVENT_KIND_TURN_STARTED,
        .data.turn_started = {.turn_id = 3, .origin = CLAW_AGENT_TURN_ORIGIN_TOOL_CALL, .source_turn_id = 1}
    };
    pthread_mutex_lock(&mock_lock);
    enqueue(find(id), &background);
    pthread_mutex_unlock(&mock_lock);
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "background");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 3, NULL);
    wait_counter(&outputs, 3);
    assert(!strcmp(output_routes[2], "A"));
    assert(resolve_route(service, id, 1, resolved_route, &resolved[1]) == ESP_OK);
    wait_counter(&resolved[1].count, 1);
    assert(resolved[1].route.request_id == 101 && !strcmp(resolved[1].route.correlation_id, "A"));
    assert(agent_host_session_submit(service, &a, id, "permission") == ESP_OK);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 4, NULL);
    atomic_store(&callback_blocked, true);
    emit(id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 42, NULL);
    for (unsigned i = 0; i < 3000 && !atomic_load(&callback_entered); ++i) {
        usleep(1000);
    }
    assert(atomic_load(&callback_entered));
    assert(agent_host_session_respond(service, &host, id, 42, "racing") == ESP_ERR_INVALID_STATE);
    atomic_store(&callback_blocked, false);
    wait_counter(&pending, 1);
    // Publication completion and callback counters are distinct; retry only the no-side-effect busy result.
    esp_err_t err = ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; i < 100 && err == ESP_ERR_INVALID_STATE; ++i) {
        err = agent_host_session_respond(service, &host, id, 42, "yes");
        usleep(1000);
    }
    assert(err == ESP_OK && atomic_load(&responses) == 1 && atomic_load(&responded) == 1);
    assert(agent_host_session_respond(service, &host, id, 42, "stale") == ESP_ERR_INVALID_STATE);
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "01234567890123456");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    wait_counter(&errors, 1);
    assert(atomic_load(&outputs) == 3);
    emit(id, CLAW_AGENT_EVENT_KIND_ERROR, 0, "failure");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "hidden");
    emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 4, NULL);
    wait_counter(&errors, 2);
    uint32_t child = new_session(&model);
    claw_execution_context_t other = model;
    other.session_id = 8;
    assert(agent_host_session_submit(service, &other, child, "no") == ESP_ERR_NOT_ALLOWED);
    other = model;
    other.session_id = id;
    assert(agent_host_session_cancel(service, &other, id) == ESP_ERR_NOT_ALLOWED);
    size_t visible = 0;
    assert(agent_host_session_list(service, &model, NULL, 0, &visible) == ESP_ERR_INVALID_SIZE && visible == 1);
    claw_execution_context_t mcp = model;
    mcp.source = CLAW_EXECUTION_MCP;
    assert(agent_host_session_open(service, &mcp, child) == ESP_ERR_NOT_ALLOWED);
    uint32_t mcp_id = new_session(&mcp);
    assert(agent_host_session_cancel(service, &model, mcp_id) == ESP_ERR_NOT_ALLOWED);
    mcp.session_id++;
    assert(agent_host_session_delete(service, &mcp, mcp_id) == ESP_ERR_NOT_ALLOWED);
    mcp.session_id--;
    assert(agent_host_session_delete(service, &mcp, mcp_id) == ESP_OK);
    wait_counter(&closes, 1);

    char *data, *system, *results;
    assert(asprintf(&data, "%s/data", argv[1]) > 0 && asprintf(&system, "%s/system", argv[1]) > 0 &&
           asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700);
    mkdir(system, 0700);
    roots[CLAW_PATH_DATA] = data;
    roots[CLAW_PATH_SYSTEM] = system;
    claw_lua_runtime_config_t config = {.max_jobs = 8,
                                        .max_concurrent = 2,
                                        .max_script_bytes = 65536,
                                        .max_args_bytes = 65536,
                                        .max_vm_bytes = 64 * 1024,
                                        .max_result_bytes = 65536,
                                        .max_inline_result_bytes = 65536,
                                        .log_bytes = 256,
                                        .result_storage_bytes = 65536,
                                        .result_ttl_seconds = 600,
                                        .default_timeout_ms = 5000,
                                        .max_nested_depth = 4,
                                        .task_stack_bytes = 16384,
                                        .system_root = system,
                                        .data_root = data,
                                        .results_dir = results
                                       };
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    assert(lua_module_agent_register(runtime, service) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    char *json = run(runtime,
                     "local a=require('agent').session; local ids=assert(a.list()); assert(#ids==1 and "
                     "type(ids[1])=='string'); return a.submit(ids[1],'hello')",
                     &model, CLAW_LUA_JOB_DONE);
    assert(strstr(json, "accepted"));
    free(json);
    json = run(runtime,
               "local a=require('agent').session; local ids=assert(a.list()); return "
               "a.input{session_id=ids[1],request_id=0,text='new'}",
               &model, CLAW_LUA_JOB_DONE);
    free(json);
    json =
        run(runtime,
            "local a=require('agent').session; local x=assert(a.create{persistence='ephemeral'}); "
            "assert(type(x.session_id)=='string'); assert(a.open(x.session_id)); return a.submit(x.session_id,'later')",
            &model, CLAW_LUA_JOB_DONE);
    free(json);
    json = run(runtime, "return require('agent').session.list()", &other, CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":[]"));
    free(json);
    json = run(runtime, "return require('agent').session.open('1')", &model, CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "forbidden"));
    free(json);
    json = run(runtime, "return require('agent').session.input{session_id='1',text='x',channel='forged'}", &model,
               CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "unknown session option"));
    free(json);
    json = run(runtime, "return require('agent').session.open(1.5)", &model, CLAW_LUA_JOB_FAILED);
    free(json);
    assert(claw_lua_runtime_stop(runtime, 3000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    complete(child, 5, "alive");
    wait_counter(&outputs, 4);
    assert(agent_host_session_submit(service, &a, id, "delete on delivery") == ESP_OK);
    atomic_store(&delete_in_callback, true);
    complete(id, 6, "goodbye");
    wait_counter(&closes, 2);
    assert(atomic_load(&deleted) == 2);
    uint32_t failed = new_session(&host);
    atomic_store(&receive_failure_id, failed);
    wait_counter(&closes, 3);
    pthread_mutex_lock(&mock_lock);
    assert(!find(failed)->open);
    pthread_mutex_unlock(&mock_lock);
    assert(agent_host_session_open(service, &host, failed) == ESP_OK);
    assert(agent_host_session_close(service, &host, failed) == ESP_OK);
    wait_counter(&closes, 4);
    assert(resolve_route(service, id, 20000, resolved_route, &resolved[2]) == ESP_OK);
    assert(atomic_load(&resolved[2].count) == 1 && resolved[2].result == ESP_ERR_NOT_FOUND);
    atomic_store(&resolved[2].count, 0);
    assert(resolve_route(service, child, 20000, resolved_route, &resolved[2]) == ESP_OK);
    assert(atomic_load(&resolved[2].count) == 0);
    atomic_store(&hold_close, true);
    assert(agent_host_stop(service, 0) == ESP_ERR_TIMEOUT);
    wait_counter(&resolved[2].count, 1);
    assert(resolved[2].result == ESP_ERR_NOT_FOUND);
    assert(agent_host_delete(service) == ESP_ERR_INVALID_STATE);
    assert(agent_host_session_submit(service, &model, child, "stopped") == ESP_ERR_INVALID_STATE);
    pthread_mutex_lock(&mock_lock);
    for (size_t i = 0; i < 64; ++i) {
        if (sessions[i].open && sessions[i].id != external) {
            claw_agent_event_t closed = {.kind = CLAW_AGENT_EVENT_KIND_CLOSED};
            enqueue(&sessions[i], &closed);
        }
    }
    pthread_mutex_unlock(&mock_lock);
    // Pinned OUTPUT_END retries reach the sink again but never the observers.
    assert(atomic_load(&observed_ends) == atomic_load(&outputs));
    assert(agent_host_remove_observer(service, count_ends, NULL) == ESP_OK);
    assert(agent_host_stop(service, 3000) == ESP_OK);
    assert(agent_host_delete(service) == ESP_OK);
    service = NULL;
    pthread_mutex_lock(&mock_lock);
    assert(find(external)->open);
    pthread_mutex_unlock(&mock_lock);
    atomic_store(&hold_close, false);
    assert(claw_agent_session_close(external) == ESP_OK);
    claw_agent_event_t closed;
    assert(claw_agent_session_receive(external, &closed, 0) == ESP_OK);
    claw_agent_event_free(&closed);

    agent_host_mailbox_handle_t mailbox;
    assert(agent_host_mailbox_create(&mailbox) == ESP_OK);
    check_console_mailbox_limits(mailbox);
    agent_host_config_t bridge = AGENT_HOST_DEFAULT_CONFIG();
    bridge.on_event = app_bridges_agent_event;
    bridge.user_ctx = &test_bridges;
    bridge.emit_output_deltas = true;
    assert(agent_host_create(&bridge, &service) == ESP_OK);
    assert(agent_host_add_observer(service, console_observer, mailbox) == ESP_OK);
    assert(agent_host_add_observer(service, im_observer, NULL) == ESP_OK);
    id = new_session(&host);
    assert(agent_host_session_submit(service, &a, id, "hello") == ESP_OK);
    complete(id, 7, "hello");
    wait_counter(&bridge_outputs, 1);
    assert(agent_host_session_submit(service, &a, id, "approval") == ESP_OK);
    emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 8, NULL);
    atomic_store(&fail_publish, true);
    emit(id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 9, NULL);
    wait_counter(&bridge_cleared, 1);
    assert(!atomic_load(&im_pending));
    atomic_store(&fail_publish, false);
    emit(id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 10, NULL);
    wait_counter(&bridge_requests, 2);
    assert(atomic_load(&im_pending));
    err = ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; i < 100 && err == ESP_ERR_INVALID_STATE; ++i) {
        err = agent_host_session_respond(service, &host, id, 10, "yes");
        usleep(1000);
    }
    assert(err == ESP_OK);
    wait_counter(&bridge_cleared, 2);
    assert(agent_host_session_delete(service, &host, id) == ESP_OK);
    wait_counter(&bridge_closed, 1);
    assert(atomic_load(&bridge_deleted) == 1);
    // CLI is another observer, never a second receiver of the Rust stream.
    const claw_execution_context_t console = {.source = CLAW_EXECUTION_CONSOLE, .principal = "console"};
    uint32_t cli_id;
    assert(agent_host_session_create(service, &console, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &cli_id) ==
           ESP_OK);
    assert(agent_host_mailbox_track(mailbox, cli_id) == ESP_OK);
    assert(agent_host_mailbox_prepare_open(mailbox, cli_id) == ESP_OK);
    assert(agent_host_session_open(service, &console, cli_id) == ESP_OK);
    assert(agent_host_session_submit(service, &console, cli_id, "cli prompt") == ESP_OK);
    char *full = malloc(32769);
    assert(full);
    memset(full, 'z', 32768);
    full[32768] = 0;
    complete(cli_id, 42, full);
    free(full);
    agent_host_mailbox_event_t copied = {0};
    assert(agent_host_mailbox_receive(mailbox, cli_id, 3000, &copied) == ESP_OK &&
           copied.kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED && copied.turn_id == 42);
    agent_host_mailbox_event_free(&copied);
    assert(agent_host_mailbox_receive(mailbox, cli_id, 3000, &copied) == ESP_OK &&
           copied.kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END && copied.turn_id == 42);
    assert(strlen(copied.text) == 32768 && copied.text[0] == 'z' && copied.text[32767] == 'z');
    agent_host_mailbox_event_free(&copied);
    assert(agent_host_mailbox_receive(mailbox, cli_id, 3000, &copied) == ESP_OK &&
           copied.kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED);
    agent_host_mailbox_event_free(&copied);
    agent_host_reply_route_t *console_route = calloc(1, sizeof(*console_route));
    assert(console_route);
    assert(agent_host_get_route(service, cli_id, 42, console_route) == ESP_OK && !console_route->channel[0]);
    free(console_route);
    assert(atomic_load(&bridge_outputs) == 1); // CLI output never sent through IM/router.
    assert(agent_host_session_submit(service, &console, cli_id, "approve") == ESP_OK);
    emit(cli_id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 43, NULL);
    emit(cli_id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 123, NULL);
    assert(agent_host_mailbox_receive(mailbox, cli_id, 3000, &copied) == ESP_OK && copied.turn_id == 43);
    agent_host_mailbox_event_free(&copied);
    assert(agent_host_mailbox_receive(mailbox, cli_id, 3000, &copied) == ESP_OK && copied.request_id == 123 &&
           copied.turn_id == 43);
    assert(strstr(copied.text, "need access") && strstr(copied.text, "Arguments:"));
    agent_host_mailbox_event_free(&copied);
    err = ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; i < 100 && err == ESP_ERR_INVALID_STATE; ++i) {
        err = agent_host_session_respond(service, &console, cli_id, 123, "yes");
        usleep(1000);
    }
    assert(err == ESP_OK && atomic_load(&bridge_requests) == 2);
    atomic_store(&hold_close, true);
    assert(agent_host_session_close(service, &console, cli_id) == ESP_OK);
    assert(agent_host_mailbox_wait_closed(mailbox, cli_id, 10) == ESP_ERR_TIMEOUT &&
           agent_host_mailbox_owns(mailbox, cli_id));
    atomic_store(&hold_close, false);
    emit(cli_id, CLAW_AGENT_EVENT_KIND_CLOSED, 0, NULL);
    assert(agent_host_mailbox_wait_closed(mailbox, cli_id, 3000) == ESP_OK);
    assert(agent_host_session_delete(service, &console, cli_id) == ESP_OK);
    agent_host_mailbox_forget(mailbox, cli_id);
    check_agent_console(service);
    assert(agent_host_stop(service, 3000) == ESP_OK);
    assert(agent_host_delete(service) == ESP_OK);
    agent_host_mailbox_delete(mailbox);
    assert(atomic_load(&allocated) == atomic_load(&frees));
    free(data);
    free(system);
    free(results);
    puts("PASS: native Agent service and production app bridge");
    return 0;
}
