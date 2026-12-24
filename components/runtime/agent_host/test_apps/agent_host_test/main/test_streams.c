/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agent_host_router_event.h"
#include "agent_host_test.h"
#include "cJSON.h"
#include "claw_agent_double.h"
#include "unity.h"

#define MAX_OUTPUTS         8
#define OUTPUT_ROUTE_BYTES  96
#define OUTPUT_TEXT_BYTES   32
#define OUTPUT_BUDGET       16
#define MAX_ROUTE_WAITERS   32
#define REJECTED_OUTPUTS    2
#define FAR_TURN            10000
#define MISSING_TURN        20000

static void admitted(esp_err_t result, void *ctx)
{
    assert(result == ESP_OK);
    atomic_store((atomic_bool *)ctx, true);
}

TEST_CASE("tool stages distinguish acceptance from final success and failure", "[agent_host][router]")
{
    const struct {
        bool ok, background;
        const char *text;
    } stages[] = {
        {true, true, "Tool running in background"},
        {true, false, "Tool completed"},
        {false, false, "Tool failed"},
    };
    claw_agent_event_t raw = {.kind = CLAW_AGENT_EVENT_KIND_TOOL_RESULT};
    raw.data.tool_result.call = (claw_agent_tool_call_event_t) {
        .name = "lua_exec", .id = "call", .arguments_json = "{}"
    };
    agent_host_event_t view = {.kind = AGENT_HOST_STREAM, .session_id = 1, .event = &raw};
    for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
        raw.data.tool_result.ok = stages[i].ok;
        raw.data.tool_result.background = stages[i].background;
        agent_host_router_event_t *routed = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, agent_host_router_event_create(&view, &routed));
        TEST_ASSERT_EQUAL_STRING("agent_stage", routed->event.event_type);
        TEST_ASSERT_EQUAL_STRING(stages[i].text, routed->event.text);
        cJSON *payload = cJSON_Parse(routed->event.payload_json);
        TEST_ASSERT_NOT_NULL(payload);
        TEST_ASSERT_EQUAL_STRING("call", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "tool_call_id")));
        TEST_ASSERT_EQUAL(stages[i].ok, cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(payload, "ok")));
        TEST_ASSERT_EQUAL(stages[i].background, cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(payload, "background")));
        cJSON_Delete(payload);
        agent_host_router_event_free(routed);
    }
}

static const claw_execution_context_t *const host = &agent_host_test_console;
static const claw_execution_context_t model = {.source = CLAW_EXECUTION_MODEL, .principal = "root", .session_id = 7};

typedef struct {
    atomic_uint count;
    esp_err_t result;
    agent_host_reply_route_t route;
} route_result_t;

// Shared with the host task callbacks of the single case in this file; reset at its start.
static struct {
    agent_host_handle_t service;
    atomic_uint observed, outputs, errors, closes, pending, responded, deleted, observed_ends, reject_outputs;
    atomic_bool callback_entered, callback_blocked, delete_in_callback;
    char output_routes[MAX_OUTPUTS][OUTPUT_ROUTE_BYTES];
    char output_texts[MAX_OUTPUTS][OUTPUT_TEXT_BYTES];
    route_result_t resolved[MAX_ROUTE_WAITERS + 1];
} s_streams;

// Callbacks run on the host task, where Unity assertions cannot unwind, so they use assert().
static esp_err_t observe(const agent_host_event_t *e, void *ctx)
{
    // Reentry must never wait on a service lock held by this callback.
    size_t count;
    esp_err_t list = agent_host_session_list(s_streams.service, host, NULL, 0, &count);
    assert(list == ESP_OK || list == ESP_ERR_INVALID_SIZE || list == ESP_ERR_INVALID_STATE);
    assert(agent_host_stop(s_streams.service, 0) == ESP_ERR_INVALID_STATE);
    if (e->kind == AGENT_HOST_RESPONDED) {
        atomic_fetch_add(&s_streams.responded, 1);
    } else if (e->kind == AGENT_HOST_DELETED) {
        atomic_fetch_add(&s_streams.deleted, 1);
    } else {
        switch (e->event->kind) {
        case CLAW_AGENT_EVENT_KIND_TURN_STARTED: {
            agent_host_reply_route_t *route = malloc(sizeof(*route));
            assert(route);
            assert(agent_host_get_route(s_streams.service, e->session_id, e->turn_id, route) == ESP_OK);
            assert(!strcmp(route->correlation_id, e->route->correlation_id));
            free(route);
            break;
        }
        case CLAW_AGENT_EVENT_KIND_OUTPUT_END: {
            if (atomic_load(&s_streams.reject_outputs)) {
                atomic_fetch_sub(&s_streams.reject_outputs, 1);
                return ESP_ERR_NOT_FINISHED;
            }
            unsigned n = atomic_load(&s_streams.outputs);
            assert(n < MAX_OUTPUTS);
            snprintf(s_streams.output_routes[n], OUTPUT_ROUTE_BYTES, "%s", e->route->correlation_id);
            snprintf(s_streams.output_texts[n], OUTPUT_TEXT_BYTES, "%s", e->text);
            atomic_fetch_add(&s_streams.outputs, 1);
            if (atomic_exchange(&s_streams.delete_in_callback, false)) {
                assert(agent_host_session_delete(s_streams.service, host, e->session_id) == ESP_OK);
            }
            break;
        }
        case CLAW_AGENT_EVENT_KIND_ERROR:
            atomic_fetch_add(&s_streams.errors, 1);
            break;
        case CLAW_AGENT_EVENT_KIND_CLOSED:
            atomic_fetch_add(&s_streams.closes, 1);
            break;
        case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
            assert(agent_host_session_respond(s_streams.service, host, e->session_id, e->request_id, "early") == ESP_ERR_INVALID_STATE);
            atomic_store(&s_streams.callback_entered, true);
            while (atomic_load(&s_streams.callback_blocked)) {
                agent_host_test_sleep_ms(1);
            }
            atomic_fetch_add(&s_streams.pending, 1);
            break;
        case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
        case CLAW_AGENT_EVENT_KIND_REASONING_DELTA:
            assert(!"deltas reach the sink only when emit_output_deltas is set");
            break;
        default:
            break;
        }
    }
    atomic_fetch_add(&s_streams.observed, 1);
    return ESP_OK;
}

static bool count_ends(const agent_host_event_t *e, void *ctx)
{
    if (e->kind == AGENT_HOST_STREAM && e->event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END) {
        atomic_fetch_add(&s_streams.observed_ends, 1);
    }
    return false;
}

static void resolved_route(esp_err_t result, const agent_host_reply_route_t *route, void *ctx)
{
    route_result_t *out = ctx;
    assert(agent_host_stop(s_streams.service, 0) == ESP_ERR_INVALID_STATE);
    assert((result == ESP_OK) == (route != NULL));
    out->result = result;
    if (route) {
        out->route = *route;
    }
    atomic_fetch_add(&out->count, 1);
}

// The resolver itself never waits; the test driver retries while the service is busy.
static esp_err_t resolve_route(uint32_t id, uint32_t turn, route_result_t *out)
{
    esp_err_t err;
    AGENT_HOST_TEST_POLL((err = agent_host_resolve_route(s_streams.service, id, turn, resolved_route, out)) != ESP_ERR_NOT_FINISHED);
    return err;
}

// The sink rejects the first OUTPUT_END twice so retries are exercised on every completed turn.
static void complete(uint32_t id, uint32_t turn, const char *text)
{
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, turn, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, text);
    atomic_store(&s_streams.reject_outputs, REJECTED_OUTPUTS);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, turn, NULL);
}

static void check_observer_table(void)
{
    for (uintptr_t i = 1; i <= AGENT_HOST_MAX_OBSERVERS; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, agent_host_add_observer(s_streams.service, count_ends, (void *)i));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, agent_host_add_observer(s_streams.service, count_ends, NULL));
    for (uintptr_t i = 1; i <= AGENT_HOST_MAX_OBSERVERS; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, agent_host_remove_observer(s_streams.service, count_ends, (void *)i));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, agent_host_remove_observer(s_streams.service, count_ends, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_add_observer(s_streams.service, count_ends, NULL));
}

static void check_route_waiter_limit(uint32_t id)
{
    for (unsigned i = 0; i < MAX_ROUTE_WAITERS; i++) {
        TEST_ASSERT_EQUAL(ESP_OK, resolve_route(id, FAR_TURN, &s_streams.resolved[i]));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, resolve_route(id, FAR_TURN, &s_streams.resolved[MAX_ROUTE_WAITERS]));
    for (unsigned i = 0; i < MAX_ROUTE_WAITERS; i++) {
        agent_host_test_wait_counter(&s_streams.resolved[i].count, 1);
        TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, s_streams.resolved[i].result);
        atomic_store(&s_streams.resolved[i].count, 0);
    }
    TEST_ASSERT_EQUAL(0, atomic_load(&s_streams.resolved[MAX_ROUTE_WAITERS].count));
}

TEST_CASE("streams keep chat routes, authorization and output budgets per Session", "[agent_host]")
{
    memset(&s_streams, 0, sizeof(s_streams));
    route_result_t *resolved = s_streams.resolved;
    agent_host_config_t limits = AGENT_HOST_DEFAULT_CONFIG();
    limits.max_output_bytes = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, agent_host_create(&limits, &s_streams.service));
    TEST_ASSERT_NULL(s_streams.service);
    limits.on_event = observe;
    limits.max_sessions = 16;
    limits.max_streams = 4;
    limits.max_pending_inputs = 2;
    limits.max_output_bytes = OUTPUT_BUDGET;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&limits, &s_streams.service));
    agent_host_handle_t service = s_streams.service;
    check_observer_table();

    // A Session opened outside the host is never adopted.
    uint32_t external;
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_create(CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &external));
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_open(external));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_open(service, host, external));
    uint32_t id = agent_host_test_new_session(service, host);
    check_route_waiter_limit(id);

    claw_execution_context_t a = *host;
    a.channel = "web";
    a.chat_id = "chat-A";
    a.correlation_id = "A";
    a.request_id = 101;
    claw_execution_context_t b = a;
    b.chat_id = "chat-B";
    b.correlation_id = "B";
    b.request_id = 202;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_input(service, &a, id, 0, "one"));
    TEST_ASSERT_LESS_THAN_UINT(atomic_load(&claw_agent_double.submit_order), atomic_load(&claw_agent_double.interrupt_order));
    atomic_store(&claw_agent_double.fail_submit, true);
    TEST_ASSERT_EQUAL(ESP_FAIL, agent_host_session_submit(service, &b, id, "rejected"));
    atomic_store(&claw_agent_double.fail_submit, false);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(service, &b, id, "two"));
    unsigned count = atomic_load(&claw_agent_double.submits);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, agent_host_session_submit(service, &a, id, "full"));
    TEST_ASSERT_EQUAL(count, atomic_load(&claw_agent_double.submits));

    TEST_ASSERT_EQUAL(ESP_OK, resolve_route(id, 1, &resolved[0]));
    TEST_ASSERT_EQUAL(0, atomic_load(&resolved[0].count));
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_REASONING_DELTA, 0, "private");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "he");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "llo");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 1, NULL);
    agent_host_test_wait_counter(&s_streams.outputs, 1);
    TEST_ASSERT_EQUAL_STRING("hello", s_streams.output_texts[0]);
    TEST_ASSERT_EQUAL_STRING("A", s_streams.output_routes[0]);
    agent_host_test_wait_counter(&resolved[0].count, 1);
    TEST_ASSERT_EQUAL(ESP_OK, resolved[0].result);
    TEST_ASSERT_EQUAL(101, resolved[0].route.request_id);
    TEST_ASSERT_EQUAL_STRING("A", resolved[0].route.correlation_id);
    complete(id, 2, "next");
    agent_host_test_wait_counter(&s_streams.outputs, 2);
    TEST_ASSERT_EQUAL_STRING("B", s_streams.output_routes[1]);

    // A's background completion must retain A even after B has become the latest chat.
    claw_agent_event_t background = {
        .kind = CLAW_AGENT_EVENT_KIND_TURN_STARTED,
        .data.turn_started = {.turn_id = 3, .origin = CLAW_AGENT_TURN_ORIGIN_TOOL_CALL, .source_turn_id = 1}
    };
    claw_agent_double_enqueue(id, &background);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "background");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 3, NULL);
    agent_host_test_wait_counter(&s_streams.outputs, 3);
    TEST_ASSERT_EQUAL_STRING("A", s_streams.output_routes[2]);
    TEST_ASSERT_EQUAL(ESP_OK, resolve_route(id, 1, &resolved[1]));
    agent_host_test_wait_counter(&resolved[1].count, 1);
    TEST_ASSERT_EQUAL(101, resolved[1].route.request_id);
    TEST_ASSERT_EQUAL_STRING("A", resolved[1].route.correlation_id);

    // A response racing the INPUT_REQUESTED publication is refused until the sink returns.
    atomic_bool accepted = false;
    const agent_host_input_control_t control = {.sender_id = "alice", .complete = admitted, .complete_ctx = &accepted};
    esp_err_t admission;
    AGENT_HOST_TEST_POLL((admission = agent_host_session_input_async(service, &a, id, 0, "permission", &control)) != ESP_ERR_NOT_FINISHED);
    TEST_ASSERT_EQUAL(ESP_OK, admission);
    AGENT_HOST_TEST_POLL(atomic_load(&accepted));
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 4, NULL);
    atomic_store(&s_streams.callback_blocked, true);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 42, NULL);
    AGENT_HOST_TEST_POLL(atomic_load(&s_streams.callback_entered));
    TEST_ASSERT_TRUE(atomic_load(&s_streams.callback_entered));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_respond(service, host, id, 42, "racing"));
    atomic_store(&s_streams.callback_blocked, false);
    agent_host_test_wait_counter(&s_streams.pending, 1);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_test_respond(service, host, id, 42, "yes"));
    TEST_ASSERT_EQUAL(1, atomic_load(&claw_agent_double.responses));
    TEST_ASSERT_EQUAL(1, atomic_load(&s_streams.responded));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_respond(service, host, id, 42, "stale"));

    claw_agent_event_t operation = {.kind = CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED,
                                    .data.input_requested = {.request_id = 43, .kind = CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL}
                                   };
    claw_agent_double_enqueue(id, &operation);
    agent_host_test_wait_counter(&s_streams.pending, 2);
    agent_host_operation_t snapshot;
    AGENT_HOST_TEST_POLL(agent_host_session_operation(service, id, &snapshot));
    TEST_ASSERT_EQUAL(43, snapshot.request_id);
    claw_execution_context_t router = a;
    router.source = CLAW_EXECUTION_ROUTER;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_respond(service, &router, id, 43, "allow 43"));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_respond_im(service, b.channel, b.chat_id, "alice", id, 43, "allow 43"));
    char reply[32];
    TEST_ASSERT_TRUE(snapshot.code >= 1000 && snapshot.code <= 9999);
    snprintf(reply, sizeof(reply), "确认 %u", (unsigned)snapshot.code);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_respond_im(service, a.channel, a.chat_id, "bob", id, 43, reply));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_respond_im(service, a.channel, a.chat_id, NULL, id, 43, "取消"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, agent_host_session_respond_im(service, a.channel, a.chat_id, "alice", id, 43, "allow 43"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, agent_host_session_respond_im(service, a.channel, a.chat_id, "alice", id, 43, "why?"));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, agent_host_session_respond_im(service, a.channel, a.chat_id, "alice", id, 43, "确认 0000"));
    TEST_ASSERT_TRUE(agent_host_session_operation(service, id, &snapshot));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_respond_im(service, a.channel, a.chat_id, "alice", id, 43, reply));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_respond_im(service, a.channel, a.chat_id, "alice", id, 43, "allow 43"));

    TEST_ASSERT_FALSE(agent_host_session_operation(service, id, &snapshot));
    operation.data.input_requested.request_id = 44;
    claw_agent_double_enqueue(id, &operation);
    agent_host_test_wait_counter(&s_streams.pending, 3);
    AGENT_HOST_TEST_POLL(agent_host_session_operation(service, id, &snapshot));
    const claw_agent_event_t withdrawn = {.kind = CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN, .data.withdrawn_request_id = 44};
    claw_agent_double_enqueue(id, &withdrawn);
    agent_host_test_wait_counter(&s_streams.responded, 3);
    TEST_ASSERT_FALSE(agent_host_session_operation(service, id, &snapshot));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_respond_im(service, a.channel, a.chat_id, "alice", id, 44, "allow 44"));

    // Output over the budget fails the turn; text after ERROR is never delivered.
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "01234567890123456");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    agent_host_test_wait_counter(&s_streams.errors, 1);
    TEST_ASSERT_EQUAL(3, atomic_load(&s_streams.outputs));
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_ERROR, 0, "failure");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "hidden");
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 4, NULL);
    agent_host_test_wait_counter(&s_streams.errors, 2);

    // Model and MCP callers only reach the Sessions they own.
    uint32_t child = agent_host_test_new_session(service, &model);
    claw_execution_context_t other = model;
    other.session_id = model.session_id + 1;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_submit(service, &other, child, "no"));
    other.session_id = id;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_cancel(service, &other, id));
    size_t visible = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, agent_host_session_list(service, &model, NULL, 0, &visible));
    TEST_ASSERT_EQUAL(1, visible);
    claw_execution_context_t mcp = model;
    mcp.source = CLAW_EXECUTION_MCP;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_open(service, &mcp, child));
    uint32_t mcp_id = agent_host_test_new_session(service, &mcp);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_cancel(service, &model, mcp_id));
    mcp.session_id++;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_delete(service, &mcp, mcp_id));
    mcp.session_id--;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_delete(service, &mcp, mcp_id));
    agent_host_test_wait_counter(&s_streams.closes, 1);

    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(service, &model, child, "hello"));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_input(service, &model, child, 0, "new"));
    uint32_t later;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(service, &model, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &later));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(service, &model, later));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(service, &model, later, "later"));
    // Owning a child session does not grant the model approval rights.
    claw_agent_double_emit(later, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 7, NULL);
    claw_agent_double_enqueue(later, &operation);
    agent_host_test_wait_counter(&s_streams.pending, 4);
    AGENT_HOST_TEST_POLL(agent_host_session_operation(service, later, &snapshot));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_respond(service, &model, later, 44, "allow 44"));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, agent_host_session_input(service, &model, later, 44, "allow 44"));
    claw_agent_double_enqueue(later, &withdrawn);
    claw_agent_double_emit(later, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 7, NULL);
    complete(child, 5, "alive");
    agent_host_test_wait_counter(&s_streams.outputs, 4);

    // Deleting from inside the sink settles the Session after delivery.
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(service, &a, id, "delete on delivery"));
    atomic_store(&s_streams.delete_in_callback, true);
    complete(id, 6, "goodbye");
    agent_host_test_wait_counter(&s_streams.closes, 2);
    TEST_ASSERT_EQUAL(2, atomic_load(&s_streams.deleted));

    // A transient receive failure closes the stream but keeps the Session reopenable.
    uint32_t failed = agent_host_test_new_session(service, host);
    atomic_store(&claw_agent_double.receive_failure_id, failed);
    agent_host_test_wait_counter(&s_streams.closes, 3);
    TEST_ASSERT_FALSE(claw_agent_double_is_open(failed));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(service, host, failed));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_close(service, host, failed));
    agent_host_test_wait_counter(&s_streams.closes, 4);

    TEST_ASSERT_EQUAL(ESP_OK, resolve_route(id, MISSING_TURN, &resolved[2]));
    TEST_ASSERT_EQUAL(1, atomic_load(&resolved[2].count));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, resolved[2].result);
    atomic_store(&resolved[2].count, 0);
    TEST_ASSERT_EQUAL(ESP_OK, resolve_route(child, MISSING_TURN, &resolved[2]));
    TEST_ASSERT_EQUAL(0, atomic_load(&resolved[2].count));

    // Stop settles route waiters and refuses new work while streams are still closing.
    atomic_store(&claw_agent_double.hold_close, true);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, agent_host_stop(service, 0));
    agent_host_test_wait_counter(&resolved[2].count, 1);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, resolved[2].result);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_delete(service));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_submit(service, &model, child, "stopped"));
    claw_agent_double_close_all_except(external);
    // Pinned OUTPUT_END retries reach the sink again but never the observers.
    TEST_ASSERT_EQUAL(atomic_load(&s_streams.outputs), atomic_load(&s_streams.observed_ends));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_remove_observer(service, count_ends, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(service, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(service));
    s_streams.service = NULL;

    TEST_ASSERT_TRUE(claw_agent_double_is_open(external));
    atomic_store(&claw_agent_double.hold_close, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_close(external));
    claw_agent_event_t closed;
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_receive(external, &closed, 0));
    claw_agent_event_free(&closed);
}
