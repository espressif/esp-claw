/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "claw_event_router.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_module_event_publisher.h"
#include "unity.h"

#define PUBLISHER_PATH_BYTES      256
#define PUBLISHER_PAYLOAD_BYTES   64
#define PUBLISHER_STOP_TIMEOUT_MS 3000
#define PUBLISHER_WAIT_POLLS      500
#define PUBLISHER_POLL_TICKS      pdMS_TO_TICKS(10)
#define PUBLISHER_RULES_FILE      "rules.json"
#define PUBLISHER_EMPTY_RULES     "[]"

typedef struct {
    claw_event_router_handle_t router;
    char rules[PUBLISHER_PATH_BYTES];
    atomic_uint results;
    // Written by the router task before results is incremented; read after observing the increment.
    claw_event_t last;
    char last_payload[PUBLISHER_PAYLOAD_BYTES];
} publisher_fixture_t;

CLAW_TEST_LUA_EMBEDDED(event_envelope_rejects_lua);
CLAW_TEST_LUA_EMBEDDED(llm_analyze_trigger_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("event_envelope_rejects.lua", event_envelope_rejects_lua),
    CLAW_TEST_LUA_SCRIPT("llm_analyze_trigger.lua", llm_analyze_trigger_lua),
};

static publisher_fixture_t s_fixture;

static void record_result(const claw_event_t *event, const claw_event_router_result_t *result,
                          const claw_execution_context_t *execution, void *ctx)
{
    (void)result;
    (void)execution;
    publisher_fixture_t *fixture = ctx;
    fixture->last = *event;
    fixture->last.text = NULL;
    fixture->last.payload_json = NULL;
    snprintf(fixture->last_payload, sizeof(fixture->last_payload), "%s", event->payload_json ? event->payload_json : "");
    atomic_fetch_add(&fixture->results, 1);
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    publisher_fixture_t *fixture = ctx;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = fixture->rules;
    config.on_result = record_result;
    config.user_ctx = fixture;
    esp_err_t err = claw_event_router_create(&config, &fixture->router);
    return err == ESP_OK ? lua_module_event_publisher_register(runtime, fixture->router) : err;
}

void claw_test_case_setup(void)
{
    memset(&s_fixture, 0, sizeof(s_fixture));
    TEST_ASSERT(snprintf(s_fixture.rules, sizeof(s_fixture.rules), "%s/" PUBLISHER_RULES_FILE, claw_test_runner_root()) <
                (int)sizeof(s_fixture.rules));
    FILE *file = fopen(s_fixture.rules, "wb");
    TEST_ASSERT_NOT_NULL(file);
    size_t written = fwrite(PUBLISHER_EMPTY_RULES, 1, strlen(PUBLISHER_EMPTY_RULES), file);
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(strlen(PUBLISHER_EMPTY_RULES), written);
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install, .install_ctx = &s_fixture,
    };
    claw_test_lua_begin(&config);
    TEST_ASSERT_EQUAL(ESP_OK, claw_event_router_start(s_fixture.router));
}

void claw_test_case_teardown(void)
{
    claw_event_router_handle_t router = s_fixture.router;
    s_fixture.router = NULL;
    if (router) {
        claw_event_router_stop(router, PUBLISHER_STOP_TIMEOUT_MS);
    }
    // The router borrows the runtime, so stop the runtime before deleting the router.
    esp_err_t err = claw_test_lua_end();
    esp_err_t router_err = router ? claw_event_router_delete(router) : ESP_OK;
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(ESP_OK, router_err);
}

static void wait_idle(unsigned results)
{
    claw_event_router_stats_t stats = {0};
    for (unsigned i = 0; i < PUBLISHER_WAIT_POLLS; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_event_router_get_stats(s_fixture.router, &stats));
        if (atomic_load(&s_fixture.results) >= results && !stats.queued && !stats.active) {
            break;
        }
        vTaskDelay(PUBLISHER_POLL_TICKS);
    }
    TEST_ASSERT_EQUAL(results, atomic_load(&s_fixture.results));
}

TEST_CASE("event_publisher forwards a typed envelope to the router", "[event_publisher]")
{
    claw_test_lua_expect_code("local r, err = require('event_publisher').publish{source = 'sensor', event_type = 'sample',\n"
                              "    message_id = 'temperature', content_type = 'application/json', payload = {celsius = 23.5}}\n"
                              "assert(r, err and err.message)\n"
                              "assert(r.status == 'accepted' and #r.event_id > 0)\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
    wait_idle(1);
    TEST_ASSERT_EQUAL_STRING("sensor", s_fixture.last.source);
    TEST_ASSERT_EQUAL_STRING("sample", s_fixture.last.event_type);
    TEST_ASSERT_EQUAL_STRING("temperature", s_fixture.last.message_id);
    TEST_ASSERT_EQUAL_STRING("application/json", s_fixture.last.content_type);
    TEST_ASSERT_NOT_NULL(strstr(s_fixture.last_payload, "\"celsius\":23.5"));
}

TEST_CASE("event_publisher rejects malformed envelopes before admission", "[event_publisher]")
{
    claw_test_lua_expect_file("event_envelope_rejects.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
    wait_idle(1);
    TEST_ASSERT_EQUAL_STRING("explicit-id", s_fixture.last.event_id);
}

TEST_CASE("llm_analyze_trigger example publishes a trigger for a chat", "[event_publisher][example]")
{
    claw_test_lua_expect_file("llm_analyze_trigger.lua", "{\"channel\":\"web\",\"chat_id\":\"chat-1\"}", CLAW_LUA_JOB_DONE, "accepted");
    wait_idle(1);
    TEST_ASSERT_EQUAL_STRING("trigger", s_fixture.last.event_type);
    TEST_ASSERT_EQUAL_STRING("web", s_fixture.last.source_channel);
    TEST_ASSERT_EQUAL_STRING("chat-1", s_fixture.last.chat_id);
    claw_test_lua_expect_file("llm_analyze_trigger.lua", NULL, CLAW_LUA_JOB_FAILED, "missing args.channel");
}
