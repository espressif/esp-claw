/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
/* Test persistent exports and session boundaries through the actual SDK HTTP adapter. */
#include "claw_lua_value.h"
#include "claw_mcp_server.h"
#include "claw_paths.h"
#include "claw_test_runner.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host_server.h"
#include "lauxlib.h"
#include "lua_module_app.h"
#include "lua_module_mcp_server.h"
#include "lua_module_runtime.h"
#include "lua_module_thread.h"
#include "mdns.h"
#include "unity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MCP_SRV_TEST_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)
#define MCP_SRV_CONTROL_PRIORITY  6

static UBaseType_t s_saved_priority;
static unsigned s_request_id = 1;
static const claw_execution_context_t s_host = {
    .source = CLAW_EXECUTION_CONSOLE,
    .principal = "test-host",
};

static int path_allowed(lua_State *L)
{
    lua_pushboolean(L, claw_lua_runtime_path_access(L, luaL_checkstring(L, 1), false, false));
    return 1;
}

static int scope_open(lua_State *L)
{
    lua_newtable(L);
    lua_pushcfunction(L, path_allowed);
    lua_setfield(L, -2, "path_allowed");
    return 1;
}

static void write_script(const char *data_root, const char *name, const char *code)
{
    char *path = NULL;
    TEST_ASSERT_TRUE(asprintf(&path, "%s/%s.lua", data_root, name) > 0);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_TRUE(fputs(code, f) >= 0);
    TEST_ASSERT_EQUAL(0, fclose(f));
    free(path);
}

static void run_lua(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t expected)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_host, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, &s_host, 5000, &result));
    if (result.status != expected) {
        fprintf(stderr, "Unexpected Lua result: %s\n", result.json);
    }
    TEST_ASSERT_EQUAL(expected, result.status);
    claw_lua_runtime_snapshot_free(&result);
}

static cJSON *response_json(host_response_t response, int status)
{
    if (response.status != status) {
        fprintf(stderr, "HTTP status %d: %s\n", response.status, response.body);
    }
    TEST_ASSERT_EQUAL(status, response.status);
    cJSON *result = cJSON_Parse(response.body);
    free(response.body);
    TEST_ASSERT_NOT_NULL(result);
    return result;
}

static void initialize_session(char token[33])
{
    host_response_t response = host_server_request(
                                   HTTP_POST,
                                   "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{"
                                   "\"protocolVersion\":\"2025-11-25\",\"capabilities\":{},"
                                   "\"clientInfo\":{\"name\":\"test\",\"version\":\"1\"}}}",
                                   NULL, NULL, NULL);
    TEST_ASSERT_EQUAL(32, strlen(response.session));
    strcpy(token, response.session);
    cJSON *root = response_json(response, 200);
    if (!cJSON_GetObjectItem(root, "result")) {
        char *error = cJSON_PrintUnformatted(root);
        fprintf(stderr, "Initialize failed: %s\n", error);
        free(error);
    }
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(root, "result"));
    cJSON_Delete(root);

    response = host_server_request(HTTP_POST, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}",
                                   token, "2025-11-25", NULL);
    if (response.status != 202) {
        fprintf(stderr, "Initialized error %d: %s\n", response.status, response.body);
    }
    TEST_ASSERT_EQUAL(202, response.status);
    free(response.body);
}

static host_response_t call_mcp(const char *token, const char *name, const char *args)
{
    char *body = NULL;
    TEST_ASSERT_TRUE(asprintf(
                         &body,
                         "{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"tools/call\","
                         "\"params\":{\"name\":\"%s\",\"arguments\":%s}}",
                         ++s_request_id, name, args) > 0);
    host_response_t response = host_server_request(HTTP_POST, body, token, "2025-11-25", NULL);
    free(body);
    return response;
}

static cJSON *snapshot_of(cJSON *root)
{
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *value = cJSON_GetObjectItem(result, "structuredContent");
    if (!value) {
        char *json = cJSON_PrintUnformatted(root);
        fprintf(stderr, "Missing snapshot: %s\n", json);
        free(json);
    }
    TEST_ASSERT_NOT_NULL(value);
    return value;
}

static void await_running(claw_lua_runtime_handle_t runtime)
{
    for (unsigned i = 0; i < 3000; ++i) {
        char *json = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_list(runtime, &s_host, &json));
        bool running = strstr(json, "\"status\":\"running\"") != NULL;
        free(json);
        if (running) {
            return;
        }
        MCP_SRV_TEST_DELAY_MS(1);
    }
    TEST_FAIL_MESSAGE("job did not start");
}

static cJSON *object_call(const char *token, const char *name, cJSON *args)
{
    char *json = cJSON_PrintUnformatted(args);
    TEST_ASSERT_NOT_NULL(json);
    cJSON *root = response_json(call_mcp(token, name, json), 200);
    free(json);
    cJSON_Delete(args);
    return root;
}

static char *upload_script(const char *token, const char *name, const char *source)
{
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "name", name);
    cJSON_AddStringToObject(args, "content", source);
    cJSON *root = object_call(token, "lua.upload", args);
    cJSON *value = snapshot_of(root);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(value, "published")));
    char *path = strdup(cJSON_GetObjectItem(value, "path")->valuestring);
    TEST_ASSERT_NOT_NULL(path);
    cJSON_Delete(root);
    return path;
}

static cJSON *id_call(const char *token, const char *tool, const char *id)
{
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "job_id", id);
    return object_call(token, tool, args);
}

static void development_tests(claw_lua_runtime_handle_t runtime, const char *first, const char *second)
{
    cJSON *root = response_json(call_mcp(first, "device.describe", "{}"), 200);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(snapshot_of(root), "guide"));
    cJSON_Delete(root);

    root = response_json(call_mcp(first, "lua.modules", "{}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsArray(cJSON_GetObjectItem(snapshot_of(root), "modules")));
    TEST_ASSERT_TRUE(cJSON_GetNumberValue(
                         cJSON_GetObjectItem(cJSON_GetObjectItem(snapshot_of(root), "limits"), "max_concurrent")) > 0);
    cJSON_Delete(root);

    char *path = upload_script(first, "worker.lua", "print('BEGIN'); while true do end");
    char *other = upload_script(first, "worker.lua", "return {ok=true}");
    TEST_ASSERT_TRUE(strcmp(path, other) != 0);
    free(other);

    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.check", args);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(snapshot_of(root), "valid")));
    cJSON_Delete(root);

    char *jobs[4];
    for (unsigned i = 0; i < 4; ++i) {
        args = cJSON_CreateObject();
        cJSON_AddStringToObject(args, "path", path);
        cJSON_AddNumberToObject(args, "timeout_ms", 0);
        root = object_call(first, "lua.start", args);
        jobs[i] = strdup(cJSON_GetObjectItem(snapshot_of(root), "job_id")->valuestring);
        TEST_ASSERT_NOT_NULL(jobs[i]);
        cJSON_Delete(root);
    }
    await_running(runtime);

    root = response_json(call_mcp(first, "lua.jobs", "{}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsArray(cJSON_GetObjectItem(snapshot_of(root), "jobs")));
    cJSON_Delete(root);

    /* Inspection has an independent bounded VM and cannot be starved by worker saturation. */
    root = response_json(call_mcp(first, "lua.modules", "{}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsArray(cJSON_GetObjectItem(snapshot_of(root), "modules")));
    cJSON_Delete(root);

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.start", args);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    root = id_call(second, "lua.cancel", jobs[0]);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    root = id_call(second, "lua.logs", jobs[0]);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", path);
    root = object_call(second, "lua.start", args);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    for (unsigned i = 0; i < 4; ++i) {
        root = id_call(first, "lua.cancel", jobs[i]);
        cJSON_Delete(root);
        claw_lua_job_snapshot_t done = {0};
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, jobs[i], &s_host, 3000, &done));
        TEST_ASSERT_EQUAL(CLAW_LUA_JOB_STOPPED, done.status);
        claw_lua_runtime_snapshot_free(&done);
        root = id_call(first, "lua.logs", jobs[i]);
        TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(snapshot_of(root), "log_next_seq"));
        cJSON_Delete(root);
        free(jobs[i]);
    }

    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.remove", args);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(snapshot_of(root), "removed")));
    cJSON_Delete(root);
    free(path);

    path = upload_script(first, "broken.lua", "this is not Lua");
    args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.check", args);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);
    free(path);

    root = response_json(call_mcp(first, "lua.upload", "{\"name\":\"../evil.lua\",\"content\":\"return 1\"}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    root = response_json(call_mcp(first, "lua.logs", "{\"job_id\":\"x\",\"max_bytes\":1.5}"), 200);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(root, "error"));
    cJSON_Delete(root);

    root = response_json(call_mcp(first, "lua.jobs", "{\"unexpected\":true}"), 200);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(root, "error"));
    cJSON_Delete(root);

    root = response_json(call_mcp(first, "lua.modules", "{\"a\":1,\"a\":2}"), 200);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(root, "error"));
    cJSON_Delete(root);
}

void claw_test_case_setup(void)
{
    s_saved_priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, MCP_SRV_CONTROL_PRIORITY);
}

void claw_test_case_teardown(void)
{
    vTaskPrioritySet(NULL, s_saved_priority);
}

TEST_CASE("mcp server, mdns ownership, apps, async jobs and session isolation", "[mcp_server][linux]")
{
    const char *root_dir = claw_test_runner_root();
    s_request_id = 1;
    host_server_reset();
    host_apps_reset();
    host_set_path_root(CLAW_PATH_DATA, NULL);
    host_set_path_root(CLAW_PATH_SYSTEM, NULL);

    char *data = NULL;
    char *system = NULL;
    char *results = NULL;
    TEST_ASSERT_TRUE(asprintf(&data, "%s/data", root_dir) > 0);
    TEST_ASSERT_TRUE(asprintf(&system, "%s/system", root_dir) > 0);
    TEST_ASSERT_TRUE(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700);
    mkdir(system, 0700);
    host_set_path_root(CLAW_PATH_DATA, data);
    host_set_path_root(CLAW_PATH_SYSTEM, system);

    claw_lua_runtime_config_t runtime_config = {
        .max_jobs = 16,
        .max_concurrent = 4,
        .max_script_bytes = 65536,
        .max_args_bytes = 65536,
        .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 65536,
        .max_inline_result_bytes = 4096,
        .log_bytes = 256,
        .result_storage_bytes = 131072,
        .result_ttl_seconds = 600,
        .default_timeout_ms = 5000,
        .max_nested_depth = 4,
        .task_stack_bytes = 16384,
        .system_root = system,
        .data_root = data,
        .results_dir = results,
    };
    claw_lua_runtime_handle_t runtime = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&runtime_config, &runtime));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_init());
    char *apps_root = NULL;
    TEST_ASSERT_TRUE(asprintf(&apps_root, "%s/apps", data) > 0);
    TEST_ASSERT_EQUAL(0, mkdir(apps_root, 0700));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_add_directory(apps_root));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_reload());
    claw_app_service_handle_t apps = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_create(&(claw_app_service_config_t) {
        .runtime = runtime,
    }, &apps));

    mcp_mdns_handle_t discovery = NULL;
    mcp_mdns_handle_t duplicate = NULL;
    mcp_mdns_config_t identity = {
        .hostname = "test",
        .instance_name = "Test",
        .endpoint = "mcp",
        .server_port = 18791,
        .ctrl_port = 18792,
    };
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_create(&identity, &discovery));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mcp_mdns_create(&identity, &duplicate));
    TEST_ASSERT_EQUAL_UINT(0, host_mdns_active());

    claw_mcp_server_handle_t server = NULL;
    claw_mcp_server_config_t config = {
        .runtime = runtime,
        .apps = apps,
        .discovery = discovery,
        .development_enabled = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_create(&config, &server));
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_start(server));
    TEST_ASSERT_EQUAL_UINT32(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, host_server_task_caps());
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    TEST_ASSERT_EQUAL_UINT(0, host_mdns_active());

    cJSON *resumed_discovery = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_query_devices(discovery, 10, true, &resumed_discovery));
    TEST_ASSERT_EQUAL_UINT(1, host_mdns_active());
    cJSON_Delete(resumed_discovery);
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    TEST_ASSERT_EQUAL_UINT(0, host_mdns_active());
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_delete(server));

    config.http_stack_in_psram = true;
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_create(&config, &server));
    host_server_fail_start();
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_mcp_server_start(server));
    TEST_ASSERT_EQUAL_UINT32(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, host_server_task_caps());
    TEST_ASSERT_FALSE(claw_mcp_server_is_running(server));

    claw_service_ref_handle_t server_reference = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_create(&server_reference));
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(server_reference, server));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_mcp_server_register(runtime, server_reference));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_runtime_register(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_thread_register(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_app_register(runtime, apps));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(runtime, "test_scope", scope_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(runtime));

    write_script(data, "echo", "return {args=args,context=require('runtime').context()}");
    write_script(data, "get", "return require('thread').get(args.id)");
    write_script(data, "long", "while true do end");
    write_script(data, "stop", "return require('mcp_server').stop()");
    write_script(data, "large", "return string.rep('x',8000)");
    write_script(data, "scope", "return require('test_scope').path_allowed(args.q)");

    const char *names[] = {"echo", "get", "long", "short", "stop", "large", "scope"};
    for (unsigned i = 0; i < 7; ++i) {
        char *code = NULL;
        TEST_ASSERT_TRUE(asprintf(
                             &code,
                             "return require('mcp_server').register_script({name='%s',description='test',"
                             "path='%s/%s.lua',properties={'q','id'},timeout_ms=%u})",
                             names[i], data, !strcmp(names[i], "short") ? "long" : names[i],
                             !strcmp(names[i], "short") ? 10 : 5000) > 0);
        run_lua(runtime, code, CLAW_LUA_JOB_DONE);
        free(code);
    }

    host_server_fail_registration();
    host_server_fail_stop();
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_mcp_server_start(server));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_mcp_server_start(server));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_mcp_server_delete(server));
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));

    host_server_fail_registration();
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_mcp_server_start(server));
    run_lua(runtime, "return require('mcp_server').start()", CLAW_LUA_JOB_DONE);
    TEST_ASSERT_EQUAL_UINT32(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, host_server_task_caps());
    TEST_ASSERT_EQUAL_UINT(1, host_mdns_active());

    cJSON *devices = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_query_devices(discovery, 10, true, &devices));
    char *json = cJSON_PrintUnformatted(devices);
    TEST_ASSERT_NOT_NULL(strstr(json, "http://[2001:db8::1]:18791"));
    TEST_ASSERT_NOT_NULL(strstr(json, "\"count\":2"));
    free(json);
    cJSON_Delete(devices);

    char first[33];
    char second[33];
    initialize_session(first);
    initialize_session(second);
    TEST_ASSERT_TRUE(strcmp(first, second) != 0);
    development_tests(runtime, first, second);
    host_app_tests(first, second, data);

    cJSON *root = response_json(call_mcp(first, "echo", "{\"q\":\"hello\"}"), 200);
    cJSON *job = snapshot_of(root);
    TEST_ASSERT_EQUAL_STRING("done", cJSON_GetObjectItem(job, "status")->valuestring);
    cJSON *value = cJSON_GetObjectItem(job, "value");
    TEST_ASSERT_EQUAL_STRING("hello", cJSON_GetObjectItem(cJSON_GetObjectItem(value, "args"), "q")->valuestring);
    TEST_ASSERT_EQUAL_STRING("mcp", cJSON_GetObjectItem(cJSON_GetObjectItem(value, "context"), "source")->valuestring);
    char *job_id = strdup(cJSON_GetObjectItem(job, "job_id")->valuestring);
    cJSON_Delete(root);

    char *args = NULL;
    TEST_ASSERT_TRUE(asprintf(&args, "{\"id\":\"%s\"}", job_id) > 0);
    root = response_json(call_mcp(second, "get", args), 200);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);
    root = response_json(call_mcp(first, "get", args), 200);
    TEST_ASSERT_EQUAL_STRING("done", cJSON_GetObjectItem(snapshot_of(root), "status")->valuestring);
    cJSON_Delete(root);
    free(args);
    free(job_id);

    root = response_json(call_mcp(first, "stop", "{}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    root = response_json(call_mcp(first, "large", "{}"), 200);
    char *large_id = strdup(cJSON_GetObjectItem(snapshot_of(root), "job_id")->valuestring);
    TEST_ASSERT_NOT_NULL(large_id);
    for (unsigned i = 0;
            i < 3000 && strcmp(cJSON_GetObjectItem(snapshot_of(root), "status")->valuestring, "done") != 0;
            ++i) {
        cJSON_Delete(root);
        MCP_SRV_TEST_DELAY_MS(1);
        root = id_call(first, "lua.jobs", large_id);
    }
    free(large_id);
    cJSON *reference = cJSON_GetObjectItem(snapshot_of(root), "result_ref");
    TEST_ASSERT_NOT_NULL(reference);
    char *reference_path = strdup(cJSON_GetObjectItem(reference, "path")->valuestring);
    cJSON_Delete(root);

    TEST_ASSERT_TRUE(asprintf(&args, "{\"q\":\"%s\"}", reference_path) > 0);
    root = response_json(call_mcp(first, "scope", args), 200);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(snapshot_of(root), "value")));
    cJSON_Delete(root);
    root = response_json(call_mcp(second, "scope", args), 200);
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(snapshot_of(root), "value")));
    cJSON_Delete(root);
    free(args);
    free(reference_path);

    host_response_t response = call_mcp(first, "echo", "{\"extra\":\"x\"}");
    root = response_json(response, 200);
    TEST_ASSERT_EQUAL(-32602, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint);
    cJSON_Delete(root);

    response = call_mcp(first, "echo", "{\"q\":\"x\",\"q\":\"y\"}");
    root = response_json(response, 200);
    TEST_ASSERT_EQUAL(-32602, cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint);
    cJSON_Delete(root);

    response = host_server_request(HTTP_GET, NULL, first, NULL, "http://untrusted");
    TEST_ASSERT_EQUAL(403, response.status);
    free(response.body);
    response = host_server_request(HTTP_GET, NULL, first, NULL, NULL);
    TEST_ASSERT_EQUAL(405, response.status);
    free(response.body);

    root = response_json(call_mcp(first, "short", "{}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);

    root = response_json(call_mcp(first, "long", "{}"), 200);
    char *active_id = strdup(cJSON_GetObjectItem(snapshot_of(root), "job_id")->valuestring);
    cJSON_Delete(root);
    /* A completed HTTP exchange must leave an accepted asynchronous job alive. */
    claw_lua_job_snapshot_t active = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_get(runtime, CLAW_LUA_JOB_BY_ID, active_id, &s_host, &active));
    TEST_ASSERT_FALSE(claw_lua_job_status_terminal(active.status));
    claw_lua_runtime_snapshot_free(&active);

    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, active_id, &s_host, 3000, &active));
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_STOPPED, active.status);
    claw_lua_runtime_snapshot_free(&active);
    free(active_id);

    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_start(server));
    initialize_session(first);
    write_script(data, "echo", "return {changed=true}");
    root = response_json(call_mcp(first, "echo", "{}"), 200);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(snapshot_of(root), "value"), "changed")));
    cJSON_Delete(root);

    response = host_server_request(HTTP_DELETE, NULL, first, "2025-11-25", NULL);
    TEST_ASSERT_EQUAL(204, response.status);
    free(response.body);
    response = call_mcp(first, "echo", "{}");
    TEST_ASSERT_EQUAL(404, response.status);
    free(response.body);

    initialize_session(first);
    host_advance_time(601LL * 1000000);
    response = call_mcp(first, "echo", "{}");
    TEST_ASSERT_EQUAL(404, response.status);
    free(response.body);

    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_stop(server));
    TEST_ASSERT_EQUAL_UINT(0, host_mdns_active());
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(runtime, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_delete(server));
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_delete(apps));
    app_registry_deinit();
    free(apps_root);
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_delete(server_reference));
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_delete(discovery));
    TEST_ASSERT_EQUAL_UINT(0, host_mdns_active());

    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_create(&identity, &discovery));
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_delete(discovery));

    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&runtime_config, &runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_mcp_server_register(runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(runtime));
    run_lua(runtime,
            "local s=require('mcp_server'); for _,f in ipairs({s.start,s.stop,s.register_script}) do "
            "local r,e=f({}); assert(r==nil and e.code=='unavailable') end",
            CLAW_LUA_JOB_DONE);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(runtime, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));

    host_set_path_root(CLAW_PATH_DATA, NULL);
    host_set_path_root(CLAW_PATH_SYSTEM, NULL);
    free(data);
    free(system);
    free(results);
}
