/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "lua_module_mcp_server.h"
#include "mcp_server_test.h"
#include "unity.h"

#define MCP_TEST_HTTP_STACK_BYTES   (12 * 1024)
#define MCP_TEST_HTTP_WAIT_S        2
#define MCP_TEST_DISCOVERY_MS       10
#define MCP_TEST_SCRIPT_TIMEOUT_MS  5000
#define MCP_TEST_SHORT_TIMEOUT_MS   10
#define MCP_TEST_CODE_BYTES         512
// One second past the server's session TTL.
#define MCP_TEST_SESSION_EXPIRED_US (601LL * 1000000)

static void assert_task_caps(uint32_t caps)
{
    const httpd_config_t *config = mcp_server_fake_config();
    TEST_ASSERT_EQUAL_HEX32(caps, config->task_caps);
    TEST_ASSERT_EQUAL(MCP_TEST_HTTP_STACK_BYTES, config->stack_size);
    TEST_ASSERT_EQUAL(MCP_TEST_HTTP_WAIT_S, config->recv_wait_timeout);
}

static char *discover_json(void)
{
    cJSON *devices = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_query_devices(mcp_test_discovery(), MCP_TEST_DISCOVERY_MS, true, &devices));
    char *json = cJSON_PrintUnformatted(devices);
    cJSON_Delete(devices);
    TEST_ASSERT_NOT_NULL(json);
    return json;
}

TEST_CASE("mcp server owns the http server and mdns advertisement", "[mcp_server]")
{
    claw_mcp_server_handle_t server = mcp_test_server();
    mcp_mdns_handle_t duplicate = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mcp_mdns_create(&(mcp_mdns_config_t) {
        .hostname = "dup", .instance_name = "Dup", .endpoint = "mcp", .server_port = 1, .ctrl_port = 2
    }, &duplicate));
    TEST_ASSERT_FALSE(mcp_server_fake_mdns_active());
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_start(server));
    assert_task_caps(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    TEST_ASSERT_FALSE(mcp_server_fake_mdns_active());
    // Discovery restarts mDNS on its own; stopping the server releases it again.
    free(discover_json());
    TEST_ASSERT_TRUE(mcp_server_fake_mdns_active());
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    TEST_ASSERT_FALSE(mcp_server_fake_mdns_active());

    claw_mcp_server_handle_t psram = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_create(&(claw_mcp_server_config_t) {
        .runtime = mcp_test_runtime(), .apps = mcp_test_apps(), .discovery = mcp_test_discovery(), .http_stack_in_psram = true
    }, &psram));
    mcp_server_fake_fail(MCP_SERVER_FAKE_FAIL_START);
    esp_err_t started = claw_mcp_server_start(psram);
    bool running = claw_mcp_server_is_running(psram);
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_delete(psram));
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, started);
    TEST_ASSERT_FALSE(running);
    assert_task_caps(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    // A half-started server refuses restart and delete until it is stopped.
    mcp_server_fake_fail(MCP_SERVER_FAKE_FAIL_REGISTRATION);
    mcp_server_fake_fail(MCP_SERVER_FAKE_FAIL_STOP);
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_mcp_server_start(server));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_mcp_server_start(server));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_mcp_server_delete(server));
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    mcp_server_fake_fail(MCP_SERVER_FAKE_FAIL_REGISTRATION);
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_mcp_server_start(server));

    mcp_test_run("return require('mcp_server').start()", CLAW_LUA_JOB_DONE);
    TEST_ASSERT_TRUE(claw_mcp_server_is_running(server));
    TEST_ASSERT_TRUE(mcp_server_fake_mdns_active());
    char *json = discover_json();
    // lwIP prints IPv6 hex digits in upper case.
    bool peer = strstr(json, "http://[2001:DB8::1]:18791") != NULL;
    bool both = strstr(json, "\"count\":2") != NULL;
    TEST_ASSERT_TRUE_MESSAGE(peer && both, json);
    free(json);
}

static void register_scripts(void)
{
    mcp_test_write_script("echo", "return {args=args,context=require('runtime').context()}");
    mcp_test_write_script("get", "return require('thread').get(args.id)");
    mcp_test_write_script("long", "while true do end");
    mcp_test_write_script("stop", "return require('mcp_server').stop()");
    mcp_test_write_script("large", "return string.rep('x',8000)");
    mcp_test_write_script("scope", "return require('test_scope').path_allowed(args.q)");
    // "short" exports the endless script with a timeout too small to finish.
    const struct {
        const char *name, *script;
        unsigned timeout_ms;
    } exports[] = {
        {"echo", "echo", MCP_TEST_SCRIPT_TIMEOUT_MS}, {"get", "get", MCP_TEST_SCRIPT_TIMEOUT_MS},
        {"long", "long", MCP_TEST_SCRIPT_TIMEOUT_MS}, {"short", "long", MCP_TEST_SHORT_TIMEOUT_MS},
        {"stop", "stop", MCP_TEST_SCRIPT_TIMEOUT_MS}, {"large", "large", MCP_TEST_SCRIPT_TIMEOUT_MS},
        {"scope", "scope", MCP_TEST_SCRIPT_TIMEOUT_MS},
    };
    for (unsigned i = 0; i < sizeof(exports) / sizeof(exports[0]); ++i) {
        char code[MCP_TEST_CODE_BYTES];
        TEST_ASSERT(snprintf(code, sizeof(code), "return require('mcp_server').register_script({name='%s',"
                             "description='test',path='%s/%s.lua',properties={'q','id'},timeout_ms=%u})", exports[i].name,
                             mcp_test_data_root(), exports[i].script, exports[i].timeout_ms) < (int)sizeof(code));
        mcp_test_run(code, CLAW_LUA_JOB_DONE);
    }
}

static char *call_job_id(const char *token, const char *name, const char *args)
{
    cJSON *root = mcp_test_response_json(mcp_test_call(token, name, args), MCP_TEST_HTTP_OK);
    char *id = strdup(cJSON_GetObjectItem(mcp_test_snapshot(root), "job_id")->valuestring);
    cJSON_Delete(root);
    TEST_ASSERT_NOT_NULL(id);
    return id;
}

static void assert_call_tool_error(const char *token, const char *name, const char *args, bool error)
{
    cJSON *root = mcp_test_response_json(mcp_test_call(token, name, args), MCP_TEST_HTTP_OK);
    bool failed = mcp_test_is_tool_error(root);
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL_MESSAGE(error, failed, name);
}

static void assert_call_rpc_error(const char *token, const char *name, const char *args, int code)
{
    cJSON *root = mcp_test_response_json(mcp_test_call(token, name, args), MCP_TEST_HTTP_OK);
    cJSON *error = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code");
    int actual = cJSON_IsNumber(error) ? error->valueint : 0;
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(code, actual);
}

static void assert_status(httpd_method_t method, const char *token, const char *protocol, const char *origin, int status)
{
    mcp_server_fake_response_t response = mcp_server_fake_request(method, NULL, token, protocol, origin);
    free(response.body);
    TEST_ASSERT_EQUAL(status, response.status);
}

static void assert_call_status(const char *token, int status)
{
    mcp_server_fake_response_t response = mcp_test_call(token, "echo", "{}");
    free(response.body);
    TEST_ASSERT_EQUAL(status, response.status);
}

static void assert_scope(const char *token, const char *args, bool allowed)
{
    cJSON *root = mcp_test_response_json(mcp_test_call(token, "scope", args), MCP_TEST_HTTP_OK);
    bool value = cJSON_IsTrue(cJSON_GetObjectItem(mcp_test_snapshot(root), "value"));
    cJSON_Delete(root);
    TEST_ASSERT_EQUAL(allowed, value);
}

// The 8 KB result is stored as a file; poll the job until its reference appears.
static char *large_result_path(const char *token)
{
    char *large_id = call_job_id(token, "large", "{}");
    cJSON *root = mcp_test_id_call(token, "lua.jobs", large_id);
    for (unsigned i = 0; i < MCP_TEST_POLL_LIMIT &&
            strcmp(cJSON_GetObjectItem(mcp_test_snapshot(root), "status")->valuestring, "done"); ++i) {
        cJSON_Delete(root);
        mcp_test_sleep_ms(1);
        root = mcp_test_id_call(token, "lua.jobs", large_id);
    }
    free(large_id);
    cJSON *reference = cJSON_GetObjectItem(mcp_test_snapshot(root), "result_ref");
    char *path = reference ? strdup(cJSON_GetObjectItem(reference, "path")->valuestring) : NULL;
    cJSON_Delete(root);
    TEST_ASSERT_NOT_NULL(path);
    return path;
}

TEST_CASE("mcp server scopes exported scripts and jobs to sessions", "[mcp_server]")
{
    register_scripts();
    char first[MCP_SERVER_FAKE_SESSION_BYTES], second[MCP_SERVER_FAKE_SESSION_BYTES];
    mcp_test_open_sessions(first, second);

    cJSON *root = mcp_test_response_json(mcp_test_call(first, "echo", "{\"q\":\"hello\"}"), MCP_TEST_HTTP_OK);
    cJSON *job = mcp_test_snapshot(root);
    cJSON *value = cJSON_GetObjectItem(job, "value");
    TEST_ASSERT_EQUAL_STRING("done", cJSON_GetObjectItem(job, "status")->valuestring);
    TEST_ASSERT_EQUAL_STRING("hello", cJSON_GetObjectItem(cJSON_GetObjectItem(value, "args"), "q")->valuestring);
    TEST_ASSERT_EQUAL_STRING("mcp", cJSON_GetObjectItem(cJSON_GetObjectItem(value, "context"), "source")->valuestring);
    char args[MCP_TEST_CODE_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"id\":\"%s\"}", cJSON_GetObjectItem(job, "job_id")->valuestring) <
                (int)sizeof(args));
    cJSON_Delete(root);
    assert_call_tool_error(second, "get", args, true);
    root = mcp_test_response_json(mcp_test_call(first, "get", args), MCP_TEST_HTTP_OK);
    TEST_ASSERT_EQUAL_STRING("done", cJSON_GetObjectItem(mcp_test_snapshot(root), "status")->valuestring);
    cJSON_Delete(root);
    assert_call_tool_error(first, "stop", "{}", true);

    // A stored result is readable only by the session that produced it.
    char *reference = large_result_path(first);
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"q\":\"%s\"}", reference) < (int)sizeof(args));
    free(reference);
    assert_scope(first, args, true);
    assert_scope(second, args, false);

    assert_call_rpc_error(first, "echo", "{\"extra\":\"x\"}", MCP_TEST_RPC_INVALID_PARAMS);
    assert_call_rpc_error(first, "echo", "{\"q\":\"x\",\"q\":\"y\"}", MCP_TEST_RPC_INVALID_PARAMS);
    assert_status(HTTP_GET, first, NULL, "http://untrusted", MCP_TEST_HTTP_FORBIDDEN);
    assert_status(HTTP_GET, first, NULL, NULL, MCP_TEST_HTTP_METHOD_NOT_ALLOWED);
    assert_call_tool_error(first, "short", "{}", true);

    // A finished HTTP exchange leaves its accepted job running; stopping the server cancels it.
    char *active_id = call_job_id(first, "long", "{}");
    claw_lua_job_snapshot_t active = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_get(mcp_test_runtime(), CLAW_LUA_JOB_BY_ID, active_id, mcp_test_host(), &active));
    bool terminal = claw_lua_job_status_terminal(active.status);
    claw_lua_runtime_snapshot_free(&active);
    TEST_ASSERT_FALSE(terminal);
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(mcp_test_server()));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(mcp_test_runtime(), CLAW_LUA_JOB_BY_ID, active_id, mcp_test_host(), MCP_TEST_JOB_TIMEOUT_MS,
                                                    &active));
    free(active_id);
    claw_lua_job_status_t stopped = active.status;
    claw_lua_runtime_snapshot_free(&active);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_STOPPED, stopped);

    // Exports read the script on every call; DELETE and expiry both end a session.
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_start(mcp_test_server()));
    mcp_test_initialize(first);
    mcp_test_write_script("echo", "return {changed=true}");
    root = mcp_test_response_json(mcp_test_call(first, "echo", "{}"), MCP_TEST_HTTP_OK);
    bool changed = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(mcp_test_snapshot(root), "value"), "changed"));
    cJSON_Delete(root);
    TEST_ASSERT_TRUE(changed);
    assert_status(HTTP_DELETE, first, MCP_TEST_PROTOCOL, NULL, MCP_TEST_HTTP_NO_CONTENT);
    assert_call_status(first, MCP_TEST_HTTP_NOT_FOUND);
    mcp_test_initialize(first);
    mcp_server_fake_advance_time(MCP_TEST_SESSION_EXPIRED_US);
    assert_call_status(first, MCP_TEST_HTTP_NOT_FOUND);
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(mcp_test_server()));
    TEST_ASSERT_FALSE(mcp_server_fake_mdns_active());
}

TEST_CASE("mcp server module reports unavailable without a server", "[mcp_server]")
{
    claw_lua_runtime_handle_t runtime = NULL;
    char results[MCP_TEST_CODE_BYTES];
    TEST_ASSERT(snprintf(results, sizeof(results), "%s/bare_results", mcp_test_data_root()) < (int)sizeof(results));
    const claw_lua_runtime_config_t config = {
        .max_jobs = 2, .max_concurrent = 1, .max_script_bytes = 4096, .max_args_bytes = 4096, .max_vm_bytes = 256 * 1024,
        .max_result_bytes = 4096, .max_inline_result_bytes = 4096, .log_bytes = 256, .result_storage_bytes = 4096,
        .result_ttl_seconds = 60, .default_timeout_ms = MCP_TEST_JOB_TIMEOUT_MS, .max_nested_depth = 1,
        .task_stack_bytes = 16384, .system_root = mcp_test_data_root(), .data_root = mcp_test_data_root(),
        .results_dir = results,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_mcp_server_register(runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(runtime));
    claw_lua_request_t request = {.code = "local s=require('mcp_server'); for _,f in ipairs({s.start,s.stop,s.register_script}) "
                                          "do local r,e=f({}); assert(r==nil and e.code=='unavailable') end"
                                 };
    claw_lua_job_id_t id;
    claw_lua_job_snapshot_t result = {0};
    esp_err_t submitted = claw_lua_runtime_submit(runtime, &request, mcp_test_host(), id);
    esp_err_t waited = submitted == ESP_OK ? claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, mcp_test_host(), MCP_TEST_JOB_TIMEOUT_MS, &result) :
                       submitted;
    claw_lua_job_status_t status = result.status;
    claw_lua_runtime_snapshot_free(&result);
    claw_lua_runtime_stop(runtime, MCP_TEST_JOB_TIMEOUT_MS);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, waited);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, status);
}
