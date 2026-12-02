/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Test persistent exports and session boundaries through the actual SDK HTTP adapter.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "claw_mcp_server.h"
#include "claw_lua_value.h"
#include "claw_paths.h"
#include "esp_http_server.h"
#include "lua_module_mcp_server.h"
#include "lua_module_runtime.h"
#include "lua_module_thread.h"
#include "lua_module_app.h"
#include "mdns.h"
#include "lauxlib.h"

static const char *roots[CLAW_PATH_ROOT_MAX];
static unsigned request_id = 1;
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

void host_advance_time(int64_t us);
void host_server_fail_registration(void);
void host_server_fail_stop(void);
void host_server_fail_start(void);
void host_app_tests(const char *session, const char *stranger, const char *data_root);
void host_command_tests(claw_app_service_handle_t apps, claw_lua_runtime_handle_t runtime, const char *root);
static const claw_execution_context_t host = {.source = CLAW_EXECUTION_CONSOLE, .principal = "test-host"};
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

static void write_script(const char *name, const char *code)
{
    char *path;
    assert(asprintf(&path, "%s/%s.lua", roots[CLAW_PATH_DATA], name) > 0);
    FILE *f = fopen(path, "w");
    assert(f);
    assert(fputs(code, f) >= 0);
    assert(!fclose(f));
    free(path);
}

static void run(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t expected)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &host, id) == ESP_OK);
    claw_lua_job_snapshot_t result = {0};
    assert(claw_lua_runtime_wait(runtime, id, &host, 5000, &result) == ESP_OK);
    if (result.status != expected) {
        fprintf(stderr, "Unexpected Lua result: %s\n", result.json);
    }
    assert(result.status == expected);
    claw_lua_runtime_snapshot_free(&result);
}

static cJSON *response_json(host_response_t response, int status)
{
    if (response.status != status) {
        fprintf(stderr, "HTTP status %d: %s\n", response.status, response.body);
    }
    assert(response.status == status);
    cJSON *result = cJSON_Parse(response.body);
    free(response.body);
    assert(result);
    return result;
}

static void initialize(char token[33])
{
    host_response_t response =
        host_server_request(HTTP_POST,
                            "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":"
                            "\"2025-11-25\",\"capabilities\":{},\"clientInfo\":{\"name\":\"test\",\"version\":\"1\"}}}",
                            NULL, NULL, NULL);
    assert(strlen(response.session) == 32);
    strcpy(token, response.session);
    cJSON *root = response_json(response, 200);
    if (!cJSON_GetObjectItem(root, "result")) {
        char *error = cJSON_PrintUnformatted(root);
        fprintf(stderr, "Initialize failed: %s\n", error);
        free(error);
    }
    assert(cJSON_GetObjectItem(root, "result"));
    cJSON_Delete(root);
    response = host_server_request(HTTP_POST, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}", token,
                                   "2025-11-25", NULL);
    if (response.status != 202) {
        fprintf(stderr, "Initialized error %d: %s\n", response.status, response.body);
    }
    assert(response.status == 202);
    free(response.body);
}

static host_response_t call(const char *token, const char *name, const char *args)
{
    char *body;
    assert(
        asprintf(
            &body,
            "{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"tools/call\",\"params\":{\"name\":\"%s\",\"arguments\":%s}}",
            ++request_id, name, args) > 0);
    host_response_t response = host_server_request(HTTP_POST, body, token, "2025-11-25", NULL);
    free(body);
    return response;
}

static cJSON *snapshot(cJSON *root)
{
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *value = cJSON_GetObjectItem(result, "structuredContent");
    if (!value) {
        char *json = cJSON_PrintUnformatted(root);
        fprintf(stderr, "Missing snapshot: %s\n", json);
        free(json);
    }
    assert(value);
    return value;
}

static void await_running(claw_lua_runtime_handle_t runtime)
{
    for (unsigned i = 0; i < 3000; ++i) {
        char *json = NULL;
        assert(claw_lua_runtime_list(runtime, &host, &json) == ESP_OK);
        bool running = strstr(json, "\"status\":\"running\"") != NULL;
        free(json);
        if (running) {
            return;
        }
        usleep(1000);
    }
    assert(!"job did not start");
}

static cJSON *object_call(const char *token, const char *name, cJSON *args)
{
    char *json = cJSON_PrintUnformatted(args);
    assert(json);
    cJSON *root = response_json(call(token, name, json), 200);
    free(json); cJSON_Delete(args);
    return root;
}

static char *upload_script(const char *token, const char *name, const char *source)
{
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "name", name);
    cJSON_AddStringToObject(args, "content", source);
    cJSON *root = object_call(token, "lua.upload", args);
    cJSON *value = snapshot(root);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(value, "published")));
    char *path = strdup(cJSON_GetObjectItem(value, "path")->valuestring);
    assert(path);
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
    cJSON *root = response_json(call(first, "device.describe", "{}"), 200);
    assert(cJSON_GetObjectItem(snapshot(root), "guide")); cJSON_Delete(root);
    root = response_json(call(first, "lua.modules", "{}"), 200);
    assert(cJSON_IsArray(cJSON_GetObjectItem(snapshot(root), "modules")));
    assert(cJSON_GetNumberValue(cJSON_GetObjectItem(cJSON_GetObjectItem(snapshot(root), "limits"), "max_concurrent")) > 0); cJSON_Delete(root);
    char *path = upload_script(first, "worker.lua", "print('BEGIN'); while true do end");
    char *other = upload_script(first, "worker.lua", "return {ok=true}");
    assert(strcmp(path, other)); free(other);
    cJSON *args = cJSON_CreateObject(); cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.check", args);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(snapshot(root), "valid"))); cJSON_Delete(root);
    char *jobs[4];
    for (unsigned i = 0; i < 4; ++i) {
        args = cJSON_CreateObject(); cJSON_AddStringToObject(args, "path", path); cJSON_AddNumberToObject(args, "timeout_ms", 0);
        root = object_call(first, "lua.start", args);
        jobs[i] = strdup(cJSON_GetObjectItem(snapshot(root), "job_id")->valuestring);
        cJSON_Delete(root);
    }
    await_running(runtime);
    root = response_json(call(first, "lua.jobs", "{}"), 200);
    assert(cJSON_IsArray(cJSON_GetObjectItem(snapshot(root), "jobs"))); cJSON_Delete(root);
    // Inspection has an independent bounded VM and cannot be starved by worker saturation.
    root = response_json(call(first, "lua.modules", "{}"), 200);
    assert(cJSON_IsArray(cJSON_GetObjectItem(snapshot(root), "modules"))); cJSON_Delete(root);
    args = cJSON_CreateObject(); cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.start", args);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"))); cJSON_Delete(root);
    root = id_call(second, "lua.cancel", jobs[0]);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"))); cJSON_Delete(root);
    root = id_call(second, "lua.logs", jobs[0]);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"))); cJSON_Delete(root);
    args = cJSON_CreateObject(); cJSON_AddStringToObject(args, "path", path);
    root = object_call(second, "lua.start", args);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"))); cJSON_Delete(root);
    for (unsigned i = 0; i < 4; ++i) {
        root = id_call(first, "lua.cancel", jobs[i]); cJSON_Delete(root);
        claw_lua_job_snapshot_t done = {0};
        assert(claw_lua_runtime_wait(runtime, jobs[i], &host, 3000, &done) == ESP_OK);
        assert(done.status == CLAW_LUA_JOB_STOPPED); claw_lua_runtime_snapshot_free(&done);
        root = id_call(first, "lua.logs", jobs[i]);
        assert(cJSON_GetObjectItem(snapshot(root), "log_next_seq")); cJSON_Delete(root);
        free(jobs[i]);
    }
    args = cJSON_CreateObject(); cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.remove", args);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(snapshot(root), "removed"))); cJSON_Delete(root); free(path);
    path = upload_script(first, "broken.lua", "this is not Lua");
    args = cJSON_CreateObject(); cJSON_AddStringToObject(args, "path", path);
    root = object_call(first, "lua.check", args);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"))); cJSON_Delete(root); free(path);
    root = response_json(call(first, "lua.upload", "{\"name\":\"../evil.lua\",\"content\":\"return 1\"}"), 200);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"))); cJSON_Delete(root);
    root = response_json(call(first, "lua.logs", "{\"job_id\":\"x\",\"max_bytes\":1.5}"), 200);
    assert(cJSON_GetObjectItem(root, "error")); cJSON_Delete(root);
    root = response_json(call(first, "lua.jobs", "{\"unexpected\":true}"), 200);
    assert(cJSON_GetObjectItem(root, "error")); cJSON_Delete(root);
    root = response_json(call(first, "lua.modules", "{\"a\":1,\"a\":2}"), 200);
    assert(cJSON_GetObjectItem(root, "error")); cJSON_Delete(root);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    char *data, *system, *results;
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700);
    mkdir(system, 0700);
    roots[CLAW_PATH_DATA] = data;
    roots[CLAW_PATH_SYSTEM] = system;
    claw_lua_runtime_config_t runtime_config = {.max_jobs = 16,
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
                                                .results_dir = results
                                               };
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(&runtime_config, &runtime) == ESP_OK);
    assert(app_registry_init() == ESP_OK);
    char *apps_root;
    assert(asprintf(&apps_root, "%s/apps", data) > 0);
    assert(!mkdir(apps_root, 0700));
    assert(app_registry_add_directory(apps_root) == ESP_OK);
    assert(app_registry_reload() == ESP_OK);
    claw_app_service_handle_t apps;
    assert(claw_app_service_create(&(claw_app_service_config_t) {
        .runtime = runtime
    }, &apps) == ESP_OK);
    mcp_mdns_handle_t discovery = NULL, duplicate = NULL;
    mcp_mdns_config_t identity = {
        .hostname = "test", .instance_name = "Test", .endpoint = "mcp", .server_port = 18791, .ctrl_port = 18792
    };
    assert(mcp_mdns_create(&identity, &discovery) == ESP_OK);
    assert(mcp_mdns_create(&identity, &duplicate) == ESP_ERR_INVALID_STATE);
    assert(!host_mdns_active());
    claw_mcp_server_handle_t server;
    claw_mcp_server_config_t config = {.runtime = runtime, .apps = apps, .discovery = discovery, .development_enabled = true};
    assert(claw_mcp_server_create(&config, &server) == ESP_OK);
    assert(claw_mcp_server_start(server) == ESP_OK);
    assert(host_server_task_caps() == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    assert(claw_mcp_server_stop(server) == ESP_OK);
    assert(!host_mdns_active());
    cJSON *resumed_discovery = NULL;
    assert(mcp_mdns_query_devices(discovery, 10, true, &resumed_discovery) == ESP_OK);
    assert(host_mdns_active());
    cJSON_Delete(resumed_discovery);
    assert(claw_mcp_server_stop(server) == ESP_OK);
    assert(!host_mdns_active());
    assert(claw_mcp_server_delete(server) == ESP_OK);
    config.http_stack_in_psram = true;
    assert(claw_mcp_server_create(&config, &server) == ESP_OK);
    host_server_fail_start();
    assert(claw_mcp_server_start(server) == ESP_ERR_NO_MEM);
    assert(host_server_task_caps() == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(!claw_mcp_server_is_running(server));
    claw_service_ref_handle_t server_reference;
    assert(claw_service_ref_create(&server_reference) == ESP_OK);
    assert(claw_service_ref_set(server_reference, server) == ESP_OK);
    assert(lua_module_mcp_server_register(runtime, server_reference) == ESP_OK);
    assert(lua_module_runtime_register(runtime) == ESP_OK);
    assert(lua_module_thread_register(runtime) == ESP_OK);
    assert(lua_module_app_register(runtime, apps) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "test_scope", scope_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    write_script("echo", "return {args=args,context=require('runtime').context()}");
    write_script("get", "return require('thread').get(args.id)");
    write_script("long", "while true do end");
    write_script("stop", "return require('mcp_server').stop()");
    write_script("large", "return string.rep('x',8000)");
    write_script("scope", "return require('test_scope').path_allowed(args.q)");
    const char *names[] = {"echo", "get", "long", "short", "stop", "large", "scope"};
    for (unsigned i = 0; i < 7; ++i) {
        char *code;
        assert(asprintf(&code,
                        "return "
                        "require('mcp_server').register_script({name='%s',description='test',path='%s/"
                        "%s.lua',properties={'q','id'},timeout_ms=%u})",
                        names[i], data, !strcmp(names[i], "short") ? "long" : names[i],
                        !strcmp(names[i], "short") ? 10 : 5000) > 0);
        run(runtime, code, CLAW_LUA_JOB_DONE);
        free(code);
    }
    host_server_fail_registration();
    host_server_fail_stop();
    assert(claw_mcp_server_start(server) == ESP_FAIL);
    assert(claw_mcp_server_start(server) == ESP_ERR_INVALID_STATE);
    assert(claw_mcp_server_delete(server) == ESP_ERR_INVALID_STATE);
    assert(claw_mcp_server_stop(server) == ESP_OK);
    host_server_fail_registration();
    assert(claw_mcp_server_start(server) == ESP_FAIL);
    run(runtime, "return require('mcp_server').start()", CLAW_LUA_JOB_DONE);
    assert(host_server_task_caps() == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(host_mdns_active());
    cJSON *devices = NULL;
    assert(mcp_mdns_query_devices(discovery, 10, true, &devices) == ESP_OK);
    char *json = cJSON_PrintUnformatted(devices);
    assert(strstr(json, "http://[2001:db8::1]:18791") && strstr(json, "\"count\":2"));
    free(json);
    cJSON_Delete(devices);
    char first[33], second[33];
    initialize(first);
    initialize(second);
    assert(strcmp(first, second));
    development_tests(runtime, first, second);
    host_app_tests(first, second, data);
    host_command_tests(apps, runtime, argv[1]);
    cJSON *root = response_json(call(first, "echo", "{\"q\":\"hello\"}"), 200);
    cJSON *job = snapshot(root);
    assert(!strcmp(cJSON_GetObjectItem(job, "status")->valuestring, "done"));
    cJSON *value = cJSON_GetObjectItem(job, "value");
    assert(!strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(value, "args"), "q")->valuestring, "hello"));
    assert(!strcmp(cJSON_GetObjectItem(cJSON_GetObjectItem(value, "context"), "source")->valuestring, "mcp"));
    char *job_id = strdup(cJSON_GetObjectItem(job, "job_id")->valuestring);
    cJSON_Delete(root);
    char *args;
    assert(asprintf(&args, "{\"id\":\"%s\"}", job_id) > 0);
    root = response_json(call(second, "get", args), 200);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);
    root = response_json(call(first, "get", args), 200);
    assert(!strcmp(cJSON_GetObjectItem(snapshot(root), "status")->valuestring, "done"));
    cJSON_Delete(root);
    free(args);
    free(job_id);
    root = response_json(call(first, "stop", "{}"), 200);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);
    root = response_json(call(first, "large", "{}"), 200);
    char *large_id = strdup(cJSON_GetObjectItem(snapshot(root), "job_id")->valuestring);
    assert(large_id);
    for (unsigned i = 0; i < 3000 && strcmp(cJSON_GetObjectItem(snapshot(root), "status")->valuestring, "done"); ++i) {
        cJSON_Delete(root);
        usleep(1000);
        root = id_call(first, "lua.jobs", large_id);
    }
    free(large_id);
    cJSON *reference = cJSON_GetObjectItem(snapshot(root), "result_ref");
    assert(reference);
    char *reference_path = strdup(cJSON_GetObjectItem(reference, "path")->valuestring);
    cJSON_Delete(root);
    assert(asprintf(&args, "{\"q\":\"%s\"}", reference_path) > 0);
    root = response_json(call(first, "scope", args), 200);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(snapshot(root), "value")));
    cJSON_Delete(root);
    root = response_json(call(second, "scope", args), 200);
    assert(cJSON_IsFalse(cJSON_GetObjectItem(snapshot(root), "value")));
    cJSON_Delete(root);
    free(args);
    free(reference_path);
    host_response_t response = call(first, "echo", "{\"extra\":\"x\"}");
    root = response_json(response, 200);
    assert(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint == -32602);
    cJSON_Delete(root);
    response = call(first, "echo", "{\"q\":\"x\",\"q\":\"y\"}");
    root = response_json(response, 200);
    assert(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "code")->valueint == -32602);
    cJSON_Delete(root);
    response = host_server_request(HTTP_GET, NULL, first, NULL, "http://untrusted");
    assert(response.status == 403);
    free(response.body);
    response = host_server_request(HTTP_GET, NULL, first, NULL, NULL);
    assert(response.status == 405);
    free(response.body);
    root = response_json(call(first, "short", "{}"), 200);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError")));
    cJSON_Delete(root);
    root = response_json(call(first, "long", "{}"), 200);
    char *active_id = strdup(cJSON_GetObjectItem(snapshot(root), "job_id")->valuestring);
    cJSON_Delete(root);
    // A completed HTTP exchange must leave an accepted asynchronous job alive.
    claw_lua_job_snapshot_t active = {0};
    assert(claw_lua_runtime_get(runtime, active_id, &host, &active) == ESP_OK);
    assert(!claw_lua_job_status_terminal(active.status));
    claw_lua_runtime_snapshot_free(&active);
    assert(claw_mcp_server_stop(server) == ESP_OK);
    assert(claw_lua_runtime_wait(runtime, active_id, &host, 3000, &active) == ESP_OK);
    assert(active.status == CLAW_LUA_JOB_STOPPED);
    claw_lua_runtime_snapshot_free(&active); free(active_id);
    assert(claw_mcp_server_start(server) == ESP_OK);
    initialize(first);
    write_script("echo", "return {changed=true}");
    root = response_json(call(first, "echo", "{}"), 200);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(snapshot(root), "value"), "changed")));
    cJSON_Delete(root);
    response = host_server_request(HTTP_DELETE, NULL, first, "2025-11-25", NULL);
    assert(response.status == 204);
    free(response.body);
    response = call(first, "echo", "{}");
    assert(response.status == 404);
    free(response.body);
    initialize(first);
    host_advance_time(601LL * 1000000);
    response = call(first, "echo", "{}");
    assert(response.status == 404);
    free(response.body);
    assert(claw_mcp_server_stop(server) == ESP_OK);
    assert(!host_mdns_active());
    assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(claw_mcp_server_delete(server) == ESP_OK);
    assert(claw_app_service_delete(apps) == ESP_OK);
    app_registry_deinit();
    free(apps_root);
    assert(claw_service_ref_delete(server_reference) == ESP_OK);
    assert(mcp_mdns_delete(discovery) == ESP_OK);
    assert(!host_mdns_active());
    assert(mcp_mdns_create(&identity, &discovery) == ESP_OK);
    assert(mcp_mdns_delete(discovery) == ESP_OK);
    assert(claw_lua_runtime_create(&runtime_config, &runtime) == ESP_OK);
    assert(lua_module_mcp_server_register(runtime, NULL) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    run(runtime, "local s=require('mcp_server'); for _,f in ipairs({s.start,s.stop,s.register_script}) do "
        "local r,e=f({}); assert(r==nil and e.code=='unavailable') end", CLAW_LUA_JOB_DONE);
    assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    free(data);
    free(system);
    free(results);
    puts("MCP server tests passed");
    return 0;
}
