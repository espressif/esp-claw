/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Exercise protocol behavior through real jobs rather than calling private helpers.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "host_sdk.h"
#include "claw_paths.h"
#include "claw_lua_value.h"
#include "lua_module_mcp.h"
static const char *roots[CLAW_PATH_ROOT_MAX];
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

static const claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .principal = "mcp-test", .session_id = 123};
static char *run(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status)
{
    claw_lua_request_t request = {.code = code}; claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    claw_lua_job_snapshot_t result = {0}; assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
    if (result.status != status) {
        fprintf(stderr, "Unexpected result: %s\n", result.json);
    }
    assert(result.status == status); char *json = result.json; result.json = NULL; claw_lua_runtime_snapshot_free(&result); return json;
}

static void check(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status, const char *fragment)
{
    char *json = run(runtime, code, status);
    if (!strstr(json, fragment)) {
        fprintf(stderr, "Missing %s in %s\n", fragment, json);
    }
    assert(strstr(json, fragment)); free(json); assert(!host_http_active());
}

int main(int argc, char **argv)
{
    assert(argc == 2); setvbuf(stdout, NULL, _IONBF, 0);
    char *data,*system,*results; assert(asprintf(&data, "%s/data", argv[1]) > 0); assert(asprintf(&system, "%s/system", argv[1]) > 0); assert(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700); mkdir(system, 0700); roots[CLAW_PATH_DATA] = data; roots[CLAW_PATH_SYSTEM] = system;
    claw_lua_runtime_config_t config = {.max_jobs = 4, .max_concurrent = 3, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
                                        .max_result_bytes = 65536, .max_inline_result_bytes = 65536, .log_bytes = 256, .result_storage_bytes = 65536, .result_ttl_seconds = 600,
                                        .default_timeout_ms = 5000, .max_nested_depth = 4, .task_stack_bytes = 16384, .system_root = system, .data_root = data, .results_dir = results
                                       };
    claw_lua_runtime_handle_t runtime; assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
    lua_mcp_module_handle_t module; assert(lua_module_mcp_register(runtime, "allowed.test", (mcp_mdns_handle_t)1, &module) == ESP_OK); assert(claw_lua_runtime_start(runtime) == ESP_OK);
    check(runtime, "return require('mcp').list_tools({server_url='https://allowed.test'})", CLAW_LUA_JOB_DONE, "nextCursor");
    assert(host_http_calls() == 4);
    check(runtime, "return require('mcp').call_tool({server_url='https://allowed.test',tool_name='echo',arguments={q='hi'}})", CLAW_LUA_JOB_DONE, "structuredContent");
    check(runtime, "return require('mcp').list_tools({server_url='https://allowed.test/sse',cursor='next'})", CLAW_LUA_JOB_DONE, "nextCursor");
    check(runtime, "return require('mcp').discover()", CLAW_LUA_JOB_DONE, "devices");
    const char *paths[] = {"large", "badid", "badproto", "redirect", "nul", "headers", "sessionchange", "rpc", "remote"};
    const char *errors[] = {"response_too_large", "invalid_response", "protocol_version", "http_error", "invalid_response", "response_too_large", "invalid_response", "protocol_error", "remote_error"};
    for (unsigned i = 0; i < sizeof(paths) / sizeof(*paths); ++i) {
        char *code; assert(asprintf(&code, "return require('mcp').call_tool({server_url='https://allowed.test/%s',tool_name='echo',max_response_bytes=1024})", paths[i]) > 0);
        check(runtime, code, CLAW_LUA_JOB_FAILED, errors[i]); free(code);
    }
    check(runtime, "local r,e=require('mcp').call_tool({server_url='https://allowed.test/remote',tool_name='x'}); assert(not r and e.result.isError); return e.result.content[1].text", CLAW_LUA_JOB_DONE, "failed");
    unsigned calls = host_http_calls();
    check(runtime, "return require('mcp').list_tools({server_url='https://denied.test'})", CLAW_LUA_JOB_FAILED, "host_denied");
    check(runtime, "return require('mcp').call_tool({server_url='https://allowed.test',tool_name='echo',arguments={nul='a\\0b'}})", CLAW_LUA_JOB_FAILED, "NUL");
    assert(host_http_calls() == calls);
    check(runtime, "local r=require('mcp').list_tools({server_url='https://allowed.test/large',max_response_bytes=65535}); return #r.big", CLAW_LUA_JOB_DONE, "40000");
    for (int cancel = 0; cancel < 2; ++cancel) {
        host_http_pause(true); claw_lua_request_t request = {.code = cancel ?
                                                                     "return require('mcp').list_tools({server_url='https://allowed.test'})" :
                                                                     "return require('mcp').list_tools({server_url='https://allowed.test',timeout_ms=10})"
                                                            };
        claw_lua_job_id_t id; assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
        for (unsigned i = 0; i < 5000 && !host_http_started(); ++i) {
            usleep(1000);
        }
        assert(host_http_started());
        char *json = run(runtime, "return require('mcp').list_tools({server_url='https://allowed.test'})", CLAW_LUA_JOB_FAILED); assert(strstr(json, "busy")); free(json);
        if (cancel) {
            assert(claw_lua_runtime_cancel(runtime, id, &context) == ESP_OK);
        } else {
            usleep(30000);
        }
        host_http_pause(false); claw_lua_job_snapshot_t result = {0}; assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
        assert(result.status == (cancel ? CLAW_LUA_JOB_STOPPED : CLAW_LUA_JOB_FAILED)); if (!cancel)assert(strstr(result.json, "timeout")); claw_lua_runtime_snapshot_free(&result); assert(!host_http_active());
    }
    check(runtime, "return require('mcp').list_tools({server_url='https://allowed.test'})", CLAW_LUA_JOB_DONE, "tools");
    assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK); assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    free(results); free(system); free(data); puts("MCP tests passed"); return 0;
}
