/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <string.h>

#include "agent_host_console.h"
#include "agent_host_mailbox.h"
#include "agent_host_test.h"
#include "claw_agent_double.h"
#include "esp_console.h"
#include "unity.h"

#define MAILBOX_MAX_TRACKED   32
#define MAILBOX_MAX_EVENTS    16
#define MAILBOX_LARGE_BYTES   (128 * 1024)
#define CLI_OUTPUT_BYTES      (32 * 1024)
#define CLOSE_PROBE_MS        10

static bool console_observer(const agent_host_event_t *view, void *ctx)
{
    return agent_host_mailbox_observe(ctx, view, NULL);
}

static esp_err_t accept_event(const agent_host_event_t *event, void *ctx)
{
    return ESP_OK;
}

TEST_CASE("console mailbox bounds tracked Sessions, copies and queued events", "[agent_host][console]")
{
    agent_host_mailbox_handle_t mailbox;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_create(&mailbox));
    for (uint32_t i = 1; i <= MAILBOX_MAX_TRACKED; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_track(mailbox, i));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, agent_host_mailbox_track(mailbox, MAILBOX_MAX_TRACKED + 1));
    for (uint32_t i = 2; i <= MAILBOX_MAX_TRACKED; ++i) {
        agent_host_mailbox_forget(mailbox, i);
    }
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_prepare_open(mailbox, 1));
    agent_host_mailbox_open_failed(mailbox, 1);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_prepare_open(mailbox, 1));

    claw_agent_event_t raw = {.kind = CLAW_AGENT_EVENT_KIND_OUTPUT_END};
    char *large = malloc(MAILBOX_LARGE_BYTES);
    TEST_ASSERT_NOT_NULL(large);
    memset(large, 'x', MAILBOX_LARGE_BYTES - 1);
    large[MAILBOX_LARGE_BYTES - 1] = 0;
    agent_host_event_t view = {.kind = AGENT_HOST_STREAM, .session_id = 1, .event = &raw, .text = large, .turn_id = 3};
    esp_err_t error = ESP_OK;
    TEST_ASSERT_TRUE(agent_host_mailbox_observe(mailbox, &view, &error));
    TEST_ASSERT_EQUAL(ESP_OK, error);
    // Copy survives producer mutation/free; budget failure is explicit and sticky.
    large[0] = 'y';
    view.text = "overflow";
    TEST_ASSERT_TRUE(agent_host_mailbox_observe(mailbox, &view, &error));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, error);
    free(large);
    agent_host_mailbox_event_t result = {0};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, agent_host_mailbox_receive(mailbox, 1, 0, &result));
    TEST_ASSERT_NULL(result.text);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, agent_host_mailbox_wait_closed(mailbox, 1, 1));
    raw.kind = CLAW_AGENT_EVENT_KIND_CLOSED;
    TEST_ASSERT_TRUE(agent_host_mailbox_observe(mailbox, &view, &error));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_wait_closed(mailbox, 1, 0));

    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_prepare_open(mailbox, 1));
    raw.kind = CLAW_AGENT_EVENT_KIND_TOOL_RESULT;
    raw.data.tool_result.call.name = "tool";
    for (unsigned i = 0; i < MAILBOX_MAX_EVENTS; ++i) {
        TEST_ASSERT_TRUE(agent_host_mailbox_observe(mailbox, &view, &error));
        TEST_ASSERT_EQUAL(ESP_OK, error);
    }
    TEST_ASSERT_TRUE(agent_host_mailbox_observe(mailbox, &view, &error));
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, error);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, agent_host_mailbox_receive(mailbox, 1, 0, &result));
    agent_host_mailbox_forget(mailbox, 1);
    TEST_ASSERT_FALSE(agent_host_mailbox_observe(mailbox, &view, &error));
    agent_host_mailbox_delete(mailbox);
}

static void expect_mailbox_event(agent_host_mailbox_handle_t mailbox, uint32_t id, claw_agent_event_kind_t kind,
                                 uint32_t turn, agent_host_mailbox_event_t *copied)
{
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_receive(mailbox, id, AGENT_HOST_TEST_TIMEOUT_MS, copied));
    TEST_ASSERT_EQUAL(kind, copied->kind);
    TEST_ASSERT_EQUAL(turn, copied->turn_id);
}

TEST_CASE("console mailbox copies CLI streams as another observer of the Session", "[agent_host][console]")
{
    agent_host_mailbox_handle_t mailbox;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_create(&mailbox));
    agent_host_handle_t service;
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.on_event = accept_event;
    config.emit_output_deltas = true;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &service));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_add_observer(service, console_observer, mailbox));
    const claw_execution_context_t console = {.source = CLAW_EXECUTION_CONSOLE, .principal = "console"};
    uint32_t id;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(service, &console, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_track(mailbox, id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_prepare_open(mailbox, id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(service, &console, id));

    // A full-budget reply is copied whole.
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(service, &console, id, "cli prompt"));
    char *full = malloc(CLI_OUTPUT_BYTES + 1);
    TEST_ASSERT_NOT_NULL(full);
    memset(full, 'z', CLI_OUTPUT_BYTES);
    full[CLI_OUTPUT_BYTES] = 0;
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 42, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, 0, full);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 0, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 42, NULL);
    free(full);
    agent_host_mailbox_event_t copied = {0};
    expect_mailbox_event(mailbox, id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 42, &copied);
    agent_host_mailbox_event_free(&copied);
    expect_mailbox_event(mailbox, id, CLAW_AGENT_EVENT_KIND_OUTPUT_END, 42, &copied);
    TEST_ASSERT_EQUAL(CLI_OUTPUT_BYTES, strlen(copied.text));
    TEST_ASSERT_EQUAL('z', copied.text[0]);
    TEST_ASSERT_EQUAL('z', copied.text[CLI_OUTPUT_BYTES - 1]);
    agent_host_mailbox_event_free(&copied);
    expect_mailbox_event(mailbox, id, CLAW_AGENT_EVENT_KIND_TURN_ENDED, 42, &copied);
    agent_host_mailbox_event_free(&copied);
    agent_host_reply_route_t *route = calloc(1, sizeof(*route));
    TEST_ASSERT_NOT_NULL(route);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_get_route(service, id, 42, route));
    TEST_ASSERT_EQUAL_STRING("", route->channel);
    free(route);

    // Input requests carry the tool call so the CLI can show what it approves.
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_submit(service, &console, id, "approve"));
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 43, NULL);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 123, NULL);
    expect_mailbox_event(mailbox, id, CLAW_AGENT_EVENT_KIND_TURN_STARTED, 43, &copied);
    agent_host_mailbox_event_free(&copied);
    expect_mailbox_event(mailbox, id, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED, 43, &copied);
    TEST_ASSERT_EQUAL(123, copied.request_id);
    TEST_ASSERT_NOT_NULL(strstr(copied.text, "need access"));
    TEST_ASSERT_NOT_NULL(strstr(copied.text, "Arguments:"));
    agent_host_mailbox_event_free(&copied);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_test_respond(service, &console, id, 123, "yes"));

    // The mailbox keeps ownership until CLOSED is observed.
    atomic_store(&claw_agent_double.hold_close, true);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_close(service, &console, id));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, agent_host_mailbox_wait_closed(mailbox, id, CLOSE_PROBE_MS));
    TEST_ASSERT_TRUE(agent_host_mailbox_owns(mailbox, id));
    atomic_store(&claw_agent_double.hold_close, false);
    claw_agent_double_emit(id, CLAW_AGENT_EVENT_KIND_CLOSED, 0, NULL);
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_mailbox_wait_closed(mailbox, id, AGENT_HOST_TEST_TIMEOUT_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_delete(service, &console, id));
    agent_host_mailbox_forget(mailbox, id);

    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(service, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(service));
    agent_host_mailbox_delete(mailbox);
}

static int run_command(const char *line)
{
    int ret = -1;
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, esp_console_run(line, &ret), line);
    return ret;
}

TEST_CASE("console commands validate arguments and switch CLI Sessions", "[agent_host][console]")
{
    agent_host_handle_t service;
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&config, &service));
    const esp_console_config_t console_config = ESP_CONSOLE_CONFIG_DEFAULT();
    TEST_ASSERT_EQUAL(ESP_OK, esp_console_init(&console_config));
    agent_host_console_handle_t console;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, agent_host_console_create(NULL, &console));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_console_create(service, &console));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_console_register_commands(console));

    static const struct {
        const char *line;
        int ret;
    } commands[] = {
        {"session", 0}, {"ask", 1}, {"ask_once", 1}, {"respond yes", 1}, {"session 0", 1}, {"session 999", 1},
        {"skill", 1}, {"skill bogus", 1}, {"skill load", 1}, {"skill list", 0}, {"skill load demo", 0},
        {"skill load missing", 1}, {"skill reload", 0}, {"session new", 0},
        // Switching succeeds only after the console mailbox observed CLOSED for the previous Session.
        {"session new", 0},
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        TEST_ASSERT_EQUAL_MESSAGE(commands[i].ret, run_command(commands[i].line), commands[i].line);
    }

    TEST_ASSERT_EQUAL(ESP_OK, agent_host_console_delete(console));
    TEST_ASSERT_EQUAL(ESP_OK, esp_console_deinit());
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_stop(service, AGENT_HOST_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_delete(service));
}
