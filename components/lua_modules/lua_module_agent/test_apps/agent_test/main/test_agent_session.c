/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agent_host.h"
#include "claw_agent_double.h"
#include "claw_lua_runtime.h"
#include "claw_test_runner.h"
#include "lua_module_agent.h"
#include "unity.h"

#define AGENT_TEST_PATH_BYTES      256
#define AGENT_TEST_JOB_TIMEOUT_MS  5000
#define AGENT_TEST_STOP_TIMEOUT_MS 3000
#define AGENT_TEST_PARENT_SESSION  7

typedef struct {
    claw_lua_runtime_handle_t runtime;
    agent_host_handle_t service;
    char results_dir[AGENT_TEST_PATH_BYTES];
} agent_test_fixture_t;

static const claw_execution_context_t s_model = {
    .source = CLAW_EXECUTION_MODEL, .principal = "root", .session_id = AGENT_TEST_PARENT_SESSION
};
static agent_test_fixture_t s_fixture;

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    memset(&s_fixture, 0, sizeof(s_fixture));
    claw_agent_double_reset();
    TEST_ASSERT(snprintf(s_fixture.results_dir, sizeof(s_fixture.results_dir), "%s/results", root) < AGENT_TEST_PATH_BYTES);
    const claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 2, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 256 * 1024,
        .max_result_bytes = 65536, .max_inline_result_bytes = 65536, .log_bytes = 256, .result_storage_bytes = 65536,
        .result_ttl_seconds = 600, .default_timeout_ms = AGENT_TEST_JOB_TIMEOUT_MS, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .system_root = root, .data_root = root, .results_dir = s_fixture.results_dir,
    };
    const agent_host_config_t host = AGENT_HOST_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_create(&host, &s_fixture.service));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_agent_register(s_fixture.runtime, s_fixture.service));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_fixture.runtime));
}

void claw_test_case_teardown(void)
{
    // Run every step even after a failure so the next case starts from a clean double.
    agent_test_fixture_t fixture = s_fixture;
    memset(&s_fixture, 0, sizeof(s_fixture));
    const char *failed = NULL;
    if (fixture.runtime && (claw_lua_runtime_stop(fixture.runtime, AGENT_TEST_STOP_TIMEOUT_MS) != ESP_OK ||
                            claw_lua_runtime_delete(fixture.runtime) != ESP_OK)) {
        failed = "Lua runtime shutdown failed";
    }
    if (fixture.service && (agent_host_stop(fixture.service, AGENT_TEST_STOP_TIMEOUT_MS) != ESP_OK ||
                            agent_host_delete(fixture.service) != ESP_OK)) {
        failed = failed ? failed : "agent_host shutdown failed";
    }
    claw_agent_double_reset();
    TEST_ASSERT_NULL_MESSAGE(failed, failed);
}

// Run code as ctx and return the result JSON, which the caller frees.
static char *run(const char *code, const claw_execution_context_t *ctx, claw_lua_job_status_t expected)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, &request, ctx, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, id, ctx, AGENT_TEST_JOB_TIMEOUT_MS, &result));
    if (result.status != expected) {
        printf("unexpected job result: %s\n", result.json ? result.json : "(none)");
    }
    TEST_ASSERT_EQUAL(expected, result.status);
    char *json = result.json;
    result.json = NULL;
    claw_lua_runtime_snapshot_free(&result);
    return json;
}

static void expect(const char *code, const claw_execution_context_t *ctx, claw_lua_job_status_t status,
                   const char *fragment)
{
    char *json = run(code, ctx, status);
    if (fragment && !strstr(json, fragment)) {
        printf("missing \"%s\" in %s\n", fragment, json);
    }
    bool found = !fragment || strstr(json, fragment);
    free(json);
    TEST_ASSERT_TRUE(found);
}

TEST_CASE("model jobs control only the Sessions created in their scope", "[agent]")
{
    uint32_t owned;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(s_fixture.service, &s_model, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &owned));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(s_fixture.service, &s_model, owned));

    expect("local s=require('agent').session; local ids=assert(s.list()); assert(#ids==1); return s.submit(ids[1],'hello')",
           &s_model, CLAW_LUA_JOB_DONE, "accepted");
    expect("local s=require('agent').session; local ids=assert(s.list()); return s.input{session_id=ids[1],request_id=0,text='new'}",
           &s_model, CLAW_LUA_JOB_DONE, "accepted");
    TEST_ASSERT_EQUAL(2, atomic_load(&claw_agent_double.submits));
    TEST_ASSERT_LESS_THAN_UINT(atomic_load(&claw_agent_double.submit_order), atomic_load(&claw_agent_double.interrupt_order));
    expect("local s=require('agent').session; local x=assert(s.create{persistence='ephemeral'}); assert(x.status=='created'); "
           "assert(s.open(x.session_id)); assert(s.submit(x.session_id,'later')); assert(#assert(s.list())==2); "
           "return s.delete(x.session_id)",
           &s_model, CLAW_LUA_JOB_DONE, "accepted");

    // Another parent Session of the same model sees nothing; listing never grants access.
    claw_execution_context_t other = s_model;
    other.session_id = owned;
    expect("return require('agent').session.list()", &other, CLAW_LUA_JOB_DONE, "\"value\":[]");
    char code[96];
    snprintf(code, sizeof(code), "return require('agent').session.submit('%" PRIu32 "','x')", owned);
    expect(code, &other, CLAW_LUA_JOB_FAILED, "forbidden");
}

TEST_CASE("session arguments are validated before reaching the host", "[agent]")
{
    expect("return require('agent').session.open('1')", &s_model, CLAW_LUA_JOB_FAILED, "forbidden");
    expect("return require('agent').session.input{session_id='1',text='x',channel='forged'}", &s_model, CLAW_LUA_JOB_FAILED,
           "unknown session option");
    expect("return require('agent').session.open(1.5)", &s_model, CLAW_LUA_JOB_FAILED, "bad argument #1 to 'open'");
    expect("return require('agent').session.create{persistence='forever'}", &s_model, CLAW_LUA_JOB_FAILED,
           "persistence must be persistent or ephemeral");
    expect("return require('agent').session.submit('1','a\\0b')", &s_model, CLAW_LUA_JOB_FAILED, "contains NUL");
    TEST_ASSERT_EQUAL(0, atomic_load(&claw_agent_double.submits));
}
