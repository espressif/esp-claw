/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_agent_double.h"
#include "claw_lua_runtime.h"
#include "claw_test_runner.h"
#include "lua_module_skill.h"
#include "unity.h"

#define SKILL_TEST_PATH_BYTES      256
#define SKILL_TEST_FRAGMENT_BYTES  64
#define SKILL_TEST_JOB_TIMEOUT_MS  5000
#define SKILL_TEST_STOP_TIMEOUT_MS 3000

static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "skill-test"};
static claw_lua_runtime_handle_t s_runtime;
static char s_results_dir[SKILL_TEST_PATH_BYTES];

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    claw_agent_double_reset();
    TEST_ASSERT(snprintf(s_results_dir, sizeof(s_results_dir), "%s/results", root) < SKILL_TEST_PATH_BYTES);
    const claw_lua_runtime_config_t config = {
        .max_jobs = 4, .max_concurrent = 1, .max_script_bytes = 4096, .max_args_bytes = 4096, .max_vm_bytes = 128 * 1024,
        .max_result_bytes = 4096, .max_inline_result_bytes = 4096, .log_bytes = 256, .result_storage_bytes = 16384,
        .result_ttl_seconds = 600, .default_timeout_ms = SKILL_TEST_JOB_TIMEOUT_MS, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .system_root = root, .data_root = root, .results_dir = s_results_dir,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_skill_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
}

void claw_test_case_teardown(void)
{
    claw_lua_runtime_handle_t runtime = s_runtime;
    s_runtime = NULL;
    esp_err_t stop = claw_lua_runtime_stop(runtime, SKILL_TEST_STOP_TIMEOUT_MS);
    esp_err_t del = claw_lua_runtime_delete(runtime);
    claw_agent_double_reset();
    TEST_ASSERT_EQUAL(ESP_OK, stop);
    TEST_ASSERT_EQUAL(ESP_OK, del);
}

static void expect(const char *code, claw_lua_job_status_t status, const char *fragment)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, &request, &s_context, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, SKILL_TEST_JOB_TIMEOUT_MS, &result));
    bool matched = result.status == status && result.json && strstr(result.json, fragment);
    if (!matched) {
        printf("%s -> %s\n", code, result.json ? result.json : "(none)");
    }
    claw_lua_runtime_snapshot_free(&result);
    TEST_ASSERT_TRUE_MESSAGE(matched, code);
}

TEST_CASE("publish and remove return receipts and map registry errors to codes", "[skill]")
{
    expect("return require('skill').publish('weather_report')", CLAW_LUA_JOB_DONE, "\"skill_id\":\"weather_report\"");
    expect("return require('skill').remove('weather-report')", CLAW_LUA_JOB_DONE, "\"skill_id\":\"weather-report\"");
    TEST_ASSERT_EQUAL(2, atomic_load(&claw_agent_double.skill_changes));

    static const struct {
        esp_err_t result;
        const char *publish;
        const char *remove;
    } errors[] = {
        {ESP_ERR_NOT_FOUND, "skill_not_found", "skill_not_found"},
        {ESP_ERR_TIMEOUT, "busy", "busy"},
        {ESP_ERR_INVALID_ARG, "invalid_skill", "invalid_skill"},
        {ESP_ERR_INVALID_STATE, "publish_failed", "readonly_skill"},
        {ESP_FAIL, "publish_failed", "remove_failed"},
    };
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
        atomic_store(&claw_agent_double.skill_result, errors[i].result);
        char fragment[SKILL_TEST_FRAGMENT_BYTES];
        snprintf(fragment, sizeof(fragment), "\"code\":\"%s\"", errors[i].publish);
        expect("return require('skill').publish('demo')", CLAW_LUA_JOB_FAILED, fragment);
        snprintf(fragment, sizeof(fragment), "\"code\":\"%s\"", errors[i].remove);
        expect("return require('skill').remove('demo')", CLAW_LUA_JOB_FAILED, fragment);
    }
}

TEST_CASE("invalid skill ids raise argument errors before reaching the registry", "[skill]")
{
    static const char *const scripts[] = {
        "return require('skill').publish('')",
        "return require('skill').publish(string.rep('a', 64))",
        "return require('skill').publish('has space')",
        "return require('skill').remove('../escape')",
        "return require('skill').remove('a\\0b')",
        "return require('skill').publish(42)",
    };
    for (size_t i = 0; i < sizeof(scripts) / sizeof(scripts[0]); ++i) {
        expect(scripts[i], CLAW_LUA_JOB_FAILED, "bad argument #1");
    }
    expect("return require('skill').publish(string.rep('a', 63))", CLAW_LUA_JOB_DONE, "skill_id");
    TEST_ASSERT_EQUAL(1, atomic_load(&claw_agent_double.skill_changes));
}
