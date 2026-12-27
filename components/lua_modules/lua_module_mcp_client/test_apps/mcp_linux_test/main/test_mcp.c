/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Exercise protocol behavior through real jobs rather than calling private helpers. */
#include "claw_lua_value.h"
#include "claw_paths.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host_mcp_network.h"
#include "lua_module_mcp_client.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MCP_TEST_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static const claw_execution_context_t s_context = {
    .source = CLAW_EXECUTION_MODEL,
    .principal = "mcp-test",
    .session_id = 123,
};

static char *run_job(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, 5000, &result));
    if (result.status != status) {
        fprintf(stderr, "Unexpected result: %s\n", result.json);
    }
    TEST_ASSERT_EQUAL(status, result.status);
    char *json = result.json;
    result.json = NULL;
    claw_lua_runtime_snapshot_free(&result);
    return json;
}

static void check_job(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status,
                      const char *fragment)
{
    char *json = run_job(runtime, code, status);
    if (!strstr(json, fragment)) {
        fprintf(stderr, "Missing %s in %s\n", fragment, json);
    }
    TEST_ASSERT_NOT_NULL(strstr(json, fragment));
    free(json);
    TEST_ASSERT_EQUAL_UINT(0, host_http_active());
}

TEST_CASE("mcp SDK initialize, list/call, SSE, errors, limits, cancellation and cleanup", "[mcp][linux]")
{
    const char *root = claw_test_runner_root();
    host_http_reset();
    host_set_path_root(CLAW_PATH_DATA, NULL);
    host_set_path_root(CLAW_PATH_SYSTEM, NULL);

    char *data = NULL;
    char *system = NULL;
    char *results = NULL;
    TEST_ASSERT_TRUE(asprintf(&data, "%s/data", root) > 0);
    TEST_ASSERT_TRUE(asprintf(&system, "%s/system", root) > 0);
    TEST_ASSERT_TRUE(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700);
    mkdir(system, 0700);
    host_set_path_root(CLAW_PATH_DATA, data);
    host_set_path_root(CLAW_PATH_SYSTEM, system);

    claw_lua_runtime_config_t config = {
        .max_jobs = 4,
        .max_concurrent = 3,
        .max_script_bytes = 65536,
        .max_args_bytes = 65536,
        .max_vm_bytes = 512 * 1024,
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
        .results_dir = results,
    };
    claw_lua_runtime_handle_t runtime = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL));
    lua_mcp_client_module_handle_t module = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_mcp_client_register(runtime, "allowed.test", (mcp_mdns_handle_t)1, &module));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(runtime));

    check_job(runtime, "return require('mcp_client').list_tools({server_url='https://allowed.test'})",
              CLAW_LUA_JOB_DONE, "nextCursor");
    TEST_ASSERT_EQUAL_UINT(4, host_http_calls());
    check_job(runtime,
              "return require('mcp_client').call_tool({server_url='https://allowed.test',tool_name='echo',arguments={q='hi'}})",
              CLAW_LUA_JOB_DONE, "structuredContent");
    check_job(runtime, "return require('mcp_client').list_tools({server_url='https://allowed.test/sse',cursor='next'})",
              CLAW_LUA_JOB_DONE, "nextCursor");
    check_job(runtime, "return require('mcp_client').discover()", CLAW_LUA_JOB_DONE, "devices");

    const char *paths[] = {
        "large", "badid", "badproto", "redirect", "nul", "headers", "sessionchange", "rpc", "remote"
    };
    const char *errors[] = {
        "response_too_large", "invalid_response", "protocol_version", "http_error",
        "invalid_response", "response_too_large", "invalid_response", "protocol_error", "remote_error"
    };
    for (unsigned i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        char *code = NULL;
        TEST_ASSERT_TRUE(asprintf(&code,
                                  "return require('mcp_client').call_tool({server_url='https://allowed.test/%s',"
                                  "tool_name='echo',max_response_bytes=1024})", paths[i]) > 0);
        check_job(runtime, code, CLAW_LUA_JOB_FAILED, errors[i]);
        free(code);
    }

    check_job(runtime,
              "local r,e=require('mcp_client').call_tool({server_url='https://allowed.test/remote',tool_name='x'}); "
              "assert(not r and e.result.isError); return e.result.content[1].text",
              CLAW_LUA_JOB_DONE, "failed");

    unsigned calls = host_http_calls();
    check_job(runtime, "return require('mcp_client').list_tools({server_url='https://denied.test'})",
              CLAW_LUA_JOB_FAILED, "host_denied");
    check_job(runtime,
              "return require('mcp_client').call_tool({server_url='https://allowed.test',tool_name='echo',"
              "arguments={nul='a\\0b'}})",
              CLAW_LUA_JOB_FAILED, "NUL");
    TEST_ASSERT_EQUAL_UINT(calls, host_http_calls());
    check_job(runtime,
              "local r=require('mcp_client').list_tools({server_url='https://allowed.test/large',max_response_bytes=65535}); "
              "return #r.big",
              CLAW_LUA_JOB_DONE, "40000");

    for (int cancel = 0; cancel < 2; ++cancel) {
        host_http_pause(true);
        claw_lua_request_t request = {
            .code = cancel ?
            "return require('mcp_client').list_tools({server_url='https://allowed.test'})" :
            "return require('mcp_client').list_tools({server_url='https://allowed.test',timeout_ms=10})",
        };
        claw_lua_job_id_t id;
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
        for (unsigned i = 0; i < 5000 && !host_http_started(); ++i) {
            MCP_TEST_DELAY_MS(1);
        }
        TEST_ASSERT_TRUE(host_http_started());
        char *json = run_job(runtime, "return require('mcp_client').list_tools({server_url='https://allowed.test'})",
                             CLAW_LUA_JOB_FAILED);
        TEST_ASSERT_NOT_NULL(strstr(json, "busy"));
        free(json);
        if (cancel) {
            TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
        } else {
            MCP_TEST_DELAY_MS(30);
        }
        host_http_pause(false);
        claw_lua_job_snapshot_t result = {0};
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, 5000, &result));
        TEST_ASSERT_EQUAL(cancel ? CLAW_LUA_JOB_STOPPED : CLAW_LUA_JOB_FAILED, result.status);
        if (!cancel) {
            TEST_ASSERT_NOT_NULL(strstr(result.json, "timeout"));
        }
        claw_lua_runtime_snapshot_free(&result);
        TEST_ASSERT_EQUAL_UINT(0, host_http_active());
    }

    check_job(runtime, "return require('mcp_client').list_tools({server_url='https://allowed.test'})",
              CLAW_LUA_JOB_DONE, "tools");
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(runtime, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    host_set_path_root(CLAW_PATH_DATA, NULL);
    host_set_path_root(CLAW_PATH_SYSTEM, NULL);
    free(results);
    free(system);
    free(data);
}
