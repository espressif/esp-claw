/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "agent_host_test.h"
#include "claw_agent_double.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "unity.h"

#define SETTLE_MS          20
#define SHORT_STOP_MS      20
#define SUBMIT_TASK_STACK  4096

static const claw_execution_context_t *const host = &agent_host_test_console;

typedef struct {
    atomic_uint done;
    esp_err_t result;
} input_probe_t;

static void input_complete(esp_err_t result, void *ctx)
{
    input_probe_t *probe = ctx;
    probe->result = result;
    atomic_fetch_add(&probe->done, 1);
}

static esp_err_t async_input(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id,
                             input_probe_t *probe)
{
    const agent_host_input_control_t control = {.complete = input_complete, .complete_ctx = probe};
    esp_err_t err;
    while ((err = agent_host_session_input_async(h, ctx, id, 0, "async", &control)) == ESP_ERR_NOT_FINISHED) {
        agent_host_test_sleep_ms(1);
    }
    return err;
}

TEST_CASE("async input admits one pending input and binds its route on completion", "[agent_host]")
{
    agent_host_handle_t h;
    input_probe_t probe = {0};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.max_pending_inputs = 1;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &h));
    uint32_t id;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(h, host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(h, host, id));
    claw_execution_context_t ctx = *host;
    ctx.channel = "test";
    ctx.chat_id = "async-chat";
    ctx.correlation_id = "async-route";

    atomic_store(&claw_agent_double.fail_submit, true);
    TEST_ASSERT_EQUAL(ESP_FAIL, async_input(h, &ctx, id, &probe));
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.done));
    atomic_store(&claw_agent_double.fail_submit, false);
    atomic_store(&claw_agent_double.hold_input, true);
    TEST_ASSERT_EQUAL(ESP_OK, async_input(h, &ctx, id, &probe));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED, agent_host_session_submit(h, &ctx, id, "cannot overtake"));
    const agent_host_input_control_t pending = {.complete = input_complete, .complete_ctx = &probe};
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED, agent_host_session_input_async(h, &ctx, id, 0, "also cannot overtake", &pending));

    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    agent_host_test_sleep_ms(SETTLE_MS);
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.done));
    agent_host_reply_route_t *route = calloc(1, sizeof(*route));
    TEST_ASSERT_NOT_NULL(route);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, agent_host_get_route(h, id, 1, route));
    atomic_store(&claw_agent_double.hold_input, false);
    agent_host_test_wait_counter(&probe.done, 1);
    TEST_ASSERT_EQUAL(ESP_OK, probe.result);
    esp_err_t err = ESP_FAIL;
    AGENT_HOST_TEST_POLL((err = agent_host_get_route(h, id, 1, route)) == ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL_STRING("async-route", route->correlation_id);
    free(route);

    // A pending input keeps the host busy until the backend settles it as cancelled.
    atomic_store(&claw_agent_double.hold_input, true);
    TEST_ASSERT_EQUAL(ESP_OK, async_input(h, &ctx, id, &probe));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, agent_host_stop(h, SHORT_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_delete(h));
    atomic_store(&claw_agent_double.hold_input, false);
    agent_host_test_wait_counter(&probe.done, 2);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, probe.result);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(h, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(h));
}

typedef struct {
    agent_host_handle_t h;
    uint32_t id;
    bool delete_after_submit;
    atomic_bool cancel;
    atomic_uint submitted, completed, checked, started, closed;
    esp_err_t result;
} reentry_probe_t;

// Callbacks run on the host task, where Unity assertions cannot unwind, so they use assert().
static bool reentry_cancelled(void *ctx)
{
    reentry_probe_t *probe = ctx;
    size_t count;
    esp_err_t err = agent_host_session_list(probe->h, host, NULL, 0, &count);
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
        assert(agent_host_session_input_async(probe->h, host, probe->id, 0, "reentrant", &control) == ESP_OK);
        if (probe->delete_after_submit) {
            assert(agent_host_session_delete(probe->h, host, probe->id) == ESP_OK);
        } else {
            claw_agent_double_emit(probe->id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 2, NULL);
        }
        atomic_fetch_add(&probe->submitted, 1);
    } else {
        assert(event->turn_id == 2 && atomic_load(&probe->completed) == 1);
        assert(probe->result == ESP_OK);
        atomic_fetch_add(&probe->started, 1);
    }
    return ESP_OK;
}

static void check_reentrant_admission(bool deleting)
{
    reentry_probe_t probe = {.delete_after_submit = deleting};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.max_pending_inputs = 1;
    config.on_event = reentry_event;
    config.user_ctx = &probe;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &probe.h));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(probe.h, host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &probe.id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(probe.h, host, probe.id));
    atomic_store(&claw_agent_double.hold_input, true);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(probe.h, host, probe.id, "first"));
    claw_agent_double_emit(probe.id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    agent_host_test_wait_counter(&probe.submitted, 1);
    agent_host_test_wait_counter(&probe.checked, 1);
    agent_host_test_sleep_ms(SETTLE_MS);
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.completed));
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.started));
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.closed));
    if (deleting) {
        TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, agent_host_stop(probe.h, SHORT_STOP_MS));
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_delete(probe.h));
    }
    atomic_store(&claw_agent_double.hold_input, false);
    agent_host_test_wait_counter(&probe.completed, 1);
    if (deleting) {
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, probe.result);
        agent_host_test_wait_counter(&probe.closed, 1);
    } else {
        agent_host_test_wait_counter(&probe.started, 1);
        const agent_host_input_control_t control = {.stop_requested = reentry_cancelled, .stop_ctx = &probe,
                                                    .complete = reentry_complete, .complete_ctx = &probe
                                                   };
        atomic_store(&probe.cancel, true);
        uint64_t before = atomic_load(&claw_agent_double.input_token);
        TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, agent_host_session_input_async(probe.h, host, probe.id, 0, "cancelled", &control));
        TEST_ASSERT_TRUE(atomic_load(&claw_agent_double.input_token) == before);
        TEST_ASSERT_EQUAL(1, atomic_load(&probe.completed));
    }
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(probe.h, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(probe.h));
}

TEST_CASE("async input submitted from the event callback starts the next turn", "[agent_host]")
{
    check_reentrant_admission(false);
}

TEST_CASE("async input submitted before deleting its Session settles as cancelled", "[agent_host]")
{
    check_reentrant_admission(true);
}

static esp_err_t closed_reentry(const agent_host_event_t *event, void *ctx)
{
    reentry_probe_t *probe = ctx;
    if (event->kind != AGENT_HOST_STREAM) {
        return ESP_OK;
    }
    if (event->event->kind == CLAW_AGENT_EVENT_KIND_ERROR || event->event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
        const agent_host_input_control_t control = {.complete = reentry_complete, .complete_ctx = probe};
        assert(agent_host_session_input_async(probe->h, host, probe->id, 0, "closed", &control) == ESP_ERR_INVALID_STATE);
        if (event->event->kind == CLAW_AGENT_EVENT_KIND_CLOSED) {
            atomic_fetch_add(&probe->closed, 1);
        }
    }
    return ESP_OK;
}

TEST_CASE("async input is rejected while a terminal stream failure is published", "[agent_host]")
{
    reentry_probe_t probe = {0};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.on_event = closed_reentry;
    config.user_ctx = &probe;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &probe.h));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(probe.h, host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &probe.id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(probe.h, host, probe.id));
    uint64_t before = atomic_load(&claw_agent_double.input_token);
    atomic_store(&claw_agent_double.terminal_failure_id, probe.id);
    agent_host_test_wait_counter(&probe.closed, 1);
    TEST_ASSERT_TRUE(atomic_load(&claw_agent_double.input_token) == before);
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.completed));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(probe.h, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(probe.h));
}

typedef struct {
    atomic_uint count;
    esp_err_t result;
} resolve_probe_t;

static void resolved_route(esp_err_t result, const agent_host_reply_route_t *route, void *ctx)
{
    resolve_probe_t *probe = ctx;
    probe->result = result;
    atomic_fetch_add(&probe->count, 1);
}

typedef struct {
    agent_host_handle_t h;
    uint32_t id;
    SemaphoreHandle_t done;
    esp_err_t result;
} submit_probe_t;

static void blocked_submit(void *ctx)
{
    submit_probe_t *probe = ctx;
    probe->result = agent_host_session_submit(probe->h, host, probe->id, "held");
    xSemaphoreGive(probe->done);
    vTaskDelete(NULL);
}

TEST_CASE("route resolution and activity never wait on a submit in progress", "[agent_host]")
{
    submit_probe_t probe = {0};
    resolve_probe_t resolved = {0};
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.max_sessions = 1;
    config.max_streams = 1;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &probe.h));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(probe.h, host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &probe.id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(probe.h, host, probe.id));
    probe.done = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(probe.done);
    atomic_store(&claw_agent_double.hold_submit, true);
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(blocked_submit, "held_submit", SUBMIT_TASK_STACK, &probe, uxTaskPriorityGet(NULL), NULL));
    AGENT_HOST_TEST_POLL(atomic_load(&claw_agent_double.submit_held));
    TEST_ASSERT_TRUE(atomic_load(&claw_agent_double.submit_held));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED, agent_host_resolve_route(probe.h, probe.id, 1, resolved_route, &resolved));
    TEST_ASSERT_EQUAL(0, atomic_load(&resolved.count));
    agent_host_activity_t busy = {.active_turns = 7};
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FINISHED, agent_host_try_get_activity(probe.h, &busy));
    TEST_ASSERT_EQUAL(7, busy.active_turns);
    atomic_store(&claw_agent_double.hold_submit, false);
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(probe.done, pdMS_TO_TICKS(AGENT_HOST_TEST_TIMEOUT_MS)));
    vSemaphoreDelete(probe.done);
    probe.done = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, probe.result);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(probe.h, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(probe.h));
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_delete(probe.id));
}

static agent_host_activity_t wait_activity(agent_host_handle_t handle, size_t active, size_t waiting,
                                           agent_host_turn_result_t result)
{
    agent_host_activity_t activity = {0};
    bool matched = false;
    AGENT_HOST_TEST_POLL((matched = agent_host_try_get_activity(handle, &activity) == ESP_OK &&
                                    activity.active_turns == active && activity.waiting_turns == waiting &&
                                    activity.last_result == result));
    TEST_ASSERT_TRUE_MESSAGE(matched, "agent activity did not match");
    return activity;
}

static esp_err_t observe_activity_output(const agent_host_event_t *event, void *ctx)
{
    atomic_uint *output_count = ctx;
    if (event->kind == AGENT_HOST_STREAM && event->event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END) {
        atomic_fetch_add(output_count, 1);
    }
    return ESP_OK;
}

TEST_CASE("activity snapshot tracks active, waiting and completed turns", "[agent_host]")
{
    agent_host_handle_t handle;
    atomic_uint output_count = 0;
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.on_event = observe_activity_output;
    config.user_ctx = &output_count;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &handle));
    uint32_t first, second;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(handle, host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &first));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(handle, host, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &second));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(handle, host, first));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(handle, host, second));
    TEST_ASSERT_EQUAL(0, wait_activity(handle, 0, 0, AGENT_HOST_TURN_NONE).completion_seq);

    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, "intermediate");
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    agent_host_test_wait_counter(&output_count, 1);
    TEST_ASSERT_EQUAL(0, wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE).completion_seq);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 9, NULL);
    wait_activity(handle, 1, 1, AGENT_HOST_TURN_NONE);
    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 1, NULL);
    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
    wait_activity(handle, 2, 1, AGENT_HOST_TURN_NONE);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_test_respond(handle, host, first, 9, "approve"));
    wait_activity(handle, 2, 0, AGENT_HOST_TURN_NONE);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 1, NULL);
    TEST_ASSERT_EQUAL(0, wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE).completion_seq);
    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 1, NULL);
    agent_host_activity_t completed = wait_activity(handle, 0, 0, AGENT_HOST_TURN_SUCCEEDED);
    TEST_ASSERT_EQUAL(1, completed.completion_seq);
    TEST_ASSERT_TRUE(completed.completed_at_us > 0);

    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 2, NULL);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 2, NULL);
    TEST_ASSERT_EQUAL(1, wait_activity(handle, 0, 0, AGENT_HOST_TURN_NONE).completion_seq);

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
        claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, turn, NULL);
        claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
        claw_agent_double_emit(first, endings[i].event, 0, "model failed");
        claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, turn, NULL);
        agent_host_activity_t outcome = wait_activity(handle, 0, 0, endings[i].result);
        TEST_ASSERT_EQUAL(2 + i, outcome.completion_seq);
        TEST_ASSERT_TRUE(outcome.completed_at_us >= completed.completed_at_us);
    }

    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 2, NULL);
    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
    wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE);
    atomic_store(&claw_agent_double.hold_close, true);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_close(handle, host, second));
    atomic_store(&claw_agent_double.hold_close, false);
    // Shutdown can emit TURN_ENDED without a separate CANCELLED event.
    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 2, NULL);
    claw_agent_double_emit(second, CLAW_AGENT_EVENT_KIND_CLOSED, 0, NULL);
    TEST_ASSERT_EQUAL(5, wait_activity(handle, 0, 0, AGENT_HOST_TURN_CANCELLED).completion_seq);

    /* Background subagent keeps host busy after root turn ends and surfaces child approval waits. */
    atomic_store(&claw_agent_double.active_subagents, 1);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 6, NULL);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
    wait_activity(handle, 1, 0, AGENT_HOST_TURN_NONE);

    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 6, NULL);
    agent_host_activity_t subagent_busy = wait_activity(handle, 0, 0, AGENT_HOST_TURN_NONE);
    TEST_ASSERT_EQUAL(1, subagent_busy.active_subagents);
    TEST_ASSERT_EQUAL(5, subagent_busy.completion_seq);

    atomic_store(&claw_agent_double.active_subagents, 0);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 10, NULL);
    wait_activity(handle, 1, 1, AGENT_HOST_TURN_NONE);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_test_respond(handle, host, first, 10, "approve"));
    wait_activity(handle, 0, 0, AGENT_HOST_TURN_NONE);

    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 7, NULL);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, 1, NULL);
    claw_agent_double_emit(first, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 7, NULL);
    agent_host_activity_t subagent_done = wait_activity(handle, 0, 0, AGENT_HOST_TURN_SUCCEEDED);
    TEST_ASSERT_EQUAL(6, subagent_done.completion_seq);
    TEST_ASSERT_EQUAL(0, subagent_done.active_subagents);

    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(handle, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(handle));
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_delete(first));
    TEST_ASSERT_EQUAL(ESP_OK, claw_agent_session_delete(second));
}
