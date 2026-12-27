/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_runtime.h"
#include "claw_lua_value.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_module_mcp_client.h"
#include "mcp_http_fake.h"
#include "unity.h"

#define MCP_ALLOWLIST         "allowed.test"
#define MCP_SERVER            "https://allowed.test"
#define MCP_PATH_BYTES        256
#define MCP_CODE_BYTES        256
#define MCP_JOB_TIMEOUT_MS    5000
#define MCP_STOP_TIMEOUT_MS   5000
#define MCP_START_WAIT_MS     5000
#define MCP_REQUEST_TIMEOUT_MS 10
#define MCP_TIMEOUT_HOLD_MS   30
// One list_tools call performs initialize, notifications/initialized, tools/list and the session DELETE.
#define MCP_SESSION_REQUESTS  4

static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_MODEL, .principal = "mcp-test", .session_id = 123};
static claw_lua_runtime_handle_t s_runtime;
static char s_results[MCP_PATH_BYTES];
// Never dereferenced: mcp_mdns_query_devices() is wrapped by the fake.
static int s_discovery_token;

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    TEST_ASSERT(snprintf(s_results, sizeof(s_results), "%s/lua_results", root) < (int)sizeof(s_results));
    mcp_http_fake_reset();
    const claw_lua_runtime_config_t config = {
        .max_jobs = 4, .max_concurrent = 3, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 65536, .max_inline_result_bytes = 65536, .log_bytes = 256, .result_storage_bytes = 65536,
        .result_ttl_seconds = 600, .default_timeout_ms = MCP_JOB_TIMEOUT_MS, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = root, .results_dir = s_results,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_runtime, "json", claw_lua_json_open, NULL, NULL));
    lua_mcp_client_module_handle_t module = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_mcp_client_register(s_runtime, MCP_ALLOWLIST, (mcp_mdns_handle_t)&s_discovery_token, &module));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
}

void claw_test_case_teardown(void)
{
    // Clear the handle first so a failing delete cannot leak into the next case.
    claw_lua_runtime_handle_t runtime = s_runtime;
    s_runtime = NULL;
    mcp_http_fake_pause(false);
    if (runtime) {
        claw_lua_runtime_stop(runtime, MCP_STOP_TIMEOUT_MS);
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    }
}

static void submit(const char *code, claw_lua_job_id_t id)
{
    claw_lua_request_t request = {.code = code};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, &request, &s_context, id));
}

static void wait_job(const claw_lua_job_id_t id, claw_lua_job_status_t status, const char *fragment)
{
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, MCP_JOB_TIMEOUT_MS, &result));
    const char *json = result.json ? result.json : "";
    TEST_ASSERT_EQUAL_MESSAGE(status, result.status, json);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, fragment), json);
    claw_lua_runtime_snapshot_free(&result);
}

static void run_job(const char *code, claw_lua_job_status_t status, const char *fragment)
{
    claw_lua_job_id_t id;
    submit(code, id);
    wait_job(id, status, fragment);
}

// Every MCP request must have released its HTTP client once its job finished.
static void check(const char *code, claw_lua_job_status_t status, const char *fragment)
{
    run_job(code, status, fragment);
    TEST_ASSERT_EQUAL(0, mcp_http_fake_active());
}

TEST_CASE("mcp lists and calls tools over JSON and SSE", "[mcp]")
{
    check("return require('mcp_client').list_tools({server_url='" MCP_SERVER "'})", CLAW_LUA_JOB_DONE, "nextCursor");
    TEST_ASSERT_EQUAL(MCP_SESSION_REQUESTS, mcp_http_fake_calls());
    check("return require('mcp_client').call_tool({server_url='" MCP_SERVER "',tool_name='echo',arguments={q='hi'}})", CLAW_LUA_JOB_DONE, "structuredContent");
    check("return require('mcp_client').list_tools({server_url='" MCP_SERVER "/sse',cursor='next'})", CLAW_LUA_JOB_DONE, "nextCursor");
    check("return require('mcp_client').discover()", CLAW_LUA_JOB_DONE, "devices");
    check("local r=require('mcp_client').list_tools({server_url='" MCP_SERVER "/large',max_response_bytes=65535}); return #r.big", CLAW_LUA_JOB_DONE, "40000");
}

TEST_CASE("mcp maps transport and protocol failures to stable errors", "[mcp]")
{
    static const struct {
        const char *path;
        const char *error;
    } faults[] = {
        {"large", "response_too_large"}, {"badid", "invalid_response"}, {"badproto", "protocol_version"},
        {"redirect", "http_error"}, {"nul", "invalid_response"}, {"headers", "response_too_large"},
        {"sessionchange", "invalid_response"}, {"rpc", "protocol_error"}, {"remote", "remote_error"},
    };
    for (size_t i = 0; i < sizeof(faults) / sizeof(faults[0]); ++i) {
        char code[MCP_CODE_BYTES];
        TEST_ASSERT(snprintf(code, sizeof(code), "return require('mcp_client').call_tool({server_url='" MCP_SERVER "/%s',tool_name='echo',max_response_bytes=1024})",
                             faults[i].path) < (int)sizeof(code));
        check(code, CLAW_LUA_JOB_FAILED, faults[i].error);
    }
    check("local r,e=require('mcp_client').call_tool({server_url='" MCP_SERVER "/remote',tool_name='x'}); assert(not r and e.result.isError); return e.result.content[1].text",
          CLAW_LUA_JOB_DONE, "failed");
    // Rejected before any network request.
    unsigned calls = mcp_http_fake_calls();
    check("return require('mcp_client').list_tools({server_url='https://denied.test'})", CLAW_LUA_JOB_FAILED, "host_denied");
    check("return require('mcp_client').call_tool({server_url='" MCP_SERVER "',tool_name='echo',arguments={nul='a\\0b'}})", CLAW_LUA_JOB_FAILED, "NUL");
    TEST_ASSERT_EQUAL(calls, mcp_http_fake_calls());
}

static void start_held_request(const char *code, claw_lua_job_id_t id)
{
    mcp_http_fake_pause(true);
    submit(code, id);
    for (unsigned waited = 0; waited < MCP_START_WAIT_MS && !mcp_http_fake_started(); ++waited) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mcp_http_fake_started());
    // The module allows one request at a time.
    run_job("return require('mcp_client').list_tools({server_url='" MCP_SERVER "'})", CLAW_LUA_JOB_FAILED, "busy");
}

TEST_CASE("mcp bounds in-flight requests by timeout and cancellation", "[mcp]")
{
    claw_lua_job_id_t id;
    char code[MCP_CODE_BYTES];
    TEST_ASSERT(snprintf(code, sizeof(code), "return require('mcp_client').list_tools({server_url='" MCP_SERVER "',timeout_ms=%d})", MCP_REQUEST_TIMEOUT_MS) < (int)sizeof(code));
    start_held_request(code, id);
    vTaskDelay(pdMS_TO_TICKS(MCP_TIMEOUT_HOLD_MS));
    mcp_http_fake_pause(false);
    wait_job(id, CLAW_LUA_JOB_FAILED, "timeout");
    TEST_ASSERT_EQUAL(0, mcp_http_fake_active());

    start_held_request("return require('mcp_client').list_tools({server_url='" MCP_SERVER "'})", id);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
    mcp_http_fake_pause(false);
    wait_job(id, CLAW_LUA_JOB_STOPPED, "");
    TEST_ASSERT_EQUAL(0, mcp_http_fake_active());

    check("return require('mcp_client').list_tools({server_url='" MCP_SERVER "'})", CLAW_LUA_JOB_DONE, "tools");
}
