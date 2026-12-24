/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mcp_server_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_lua_value.h"
#include "claw_paths.h"
#include "claw_test_runner.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua_module_app.h"
#include "lua_module_mcp_server.h"
#include "lua_module_runtime.h"
#include "lua_module_thread.h"
#include "unity.h"

#define MCP_TEST_PATH_BYTES      256
#define MCP_TEST_DIR_MODE        0700
#define MCP_TEST_STOP_TIMEOUT_MS 5000
#define MCP_TEST_TOKEN_CHARS     32
#define MCP_TEST_SERVER_PORT     18791
#define MCP_TEST_CTRL_PORT       18792

typedef struct {
    claw_lua_runtime_handle_t runtime;
    claw_app_service_handle_t apps;
    mcp_mdns_handle_t discovery;
    claw_mcp_server_handle_t server;
    claw_service_ref_handle_t reference;
    bool registry_ready;
    UBaseType_t unity_priority;
    unsigned request_id;
    char system_root[MCP_TEST_PATH_BYTES];
    char results_dir[MCP_TEST_PATH_BYTES];
    char apps_root[MCP_TEST_PATH_BYTES];
} mcp_test_fixture_t;

static const claw_execution_context_t s_host = {.source = CLAW_EXECUTION_CONSOLE, .principal = "test-host"};
static const mcp_mdns_config_t s_identity = {
    .hostname = "test", .instance_name = "Test", .endpoint = "mcp", .server_port = MCP_TEST_SERVER_PORT,
    .ctrl_port = MCP_TEST_CTRL_PORT,
};
static mcp_test_fixture_t s_fixture;

static int scope_path_allowed(lua_State *L)
{
    lua_pushboolean(L, claw_lua_runtime_path_access(L, luaL_checkstring(L, 1), false, false));
    return 1;
}

static int scope_open(lua_State *L)
{
    lua_newtable(L);
    lua_pushcfunction(L, scope_path_allowed);
    lua_setfield(L, -2, "path_allowed");
    return 1;
}

static void child_path(char *out, const char *root, const char *name)
{
    TEST_ASSERT(snprintf(out, MCP_TEST_PATH_BYTES, "%s/%s", root, name) < MCP_TEST_PATH_BYTES);
}

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    memset(&s_fixture, 0, sizeof(s_fixture));
    mcp_server_fake_reset();
    // Requests run in the Unity task; at the default main task priority busy Lua workers would starve it.
    s_fixture.unity_priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, ((httpd_config_t)HTTPD_DEFAULT_CONFIG()).task_priority);
    child_path(s_fixture.system_root, root, "system");
    child_path(s_fixture.results_dir, root, "results");
    child_path(s_fixture.apps_root, root, "apps");
    TEST_ASSERT_EQUAL(0, mkdir(s_fixture.system_root, MCP_TEST_DIR_MODE));
    TEST_ASSERT_EQUAL(0, mkdir(s_fixture.apps_root, MCP_TEST_DIR_MODE));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, root));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_SYSTEM, s_fixture.system_root));
    // mcp_mdns reads the station address through esp_netif, which needs the TCP/IP task.
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_init());
    const claw_lua_runtime_config_t config = {
        .max_jobs = 16, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 65536, .max_inline_result_bytes = 4096, .log_bytes = 256, .result_storage_bytes = 131072,
        .result_ttl_seconds = 600, .default_timeout_ms = MCP_TEST_JOB_TIMEOUT_MS, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .system_root = s_fixture.system_root, .data_root = root, .results_dir = s_fixture.results_dir,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_init());
    s_fixture.registry_ready = true;
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_add_directory(s_fixture.apps_root));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_reload());
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_create(&(claw_app_service_config_t) {
        .runtime = s_fixture.runtime
    }, &s_fixture.apps));
    TEST_ASSERT_EQUAL(ESP_OK, mcp_mdns_create(&s_identity, &s_fixture.discovery));
    const claw_mcp_server_config_t server_config = {
        .runtime = s_fixture.runtime, .apps = s_fixture.apps, .discovery = s_fixture.discovery, .development_enabled = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_create(&server_config, &s_fixture.server));
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_create(&s_fixture.reference));
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(s_fixture.reference, s_fixture.server));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_mcp_server_register(s_fixture.runtime, s_fixture.reference));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_runtime_register(s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_thread_register(s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_app_register(s_fixture.runtime, s_fixture.apps));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fixture.runtime, "test_scope", scope_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fixture.runtime, "json", claw_lua_json_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_fixture.runtime));
}

static void cleanup_step(const char **failed, const char *step, esp_err_t err)
{
    if (err != ESP_OK && !*failed) {
        *failed = step;
    }
}

void claw_test_case_teardown(void)
{
    // Run every step even after a failure: the mDNS reservation is process wide and would break later cases.
    mcp_test_fixture_t fixture = s_fixture;
    memset(&s_fixture, 0, sizeof(s_fixture));
    const char *failed = NULL;
    if (fixture.server) {
        cleanup_step(&failed, "server stop", claw_mcp_server_stop(fixture.server));
    }
    if (fixture.runtime) {
        claw_lua_runtime_stop(fixture.runtime, MCP_TEST_STOP_TIMEOUT_MS);
        cleanup_step(&failed, "runtime delete", claw_lua_runtime_delete(fixture.runtime));
    }
    if (fixture.server) {
        cleanup_step(&failed, "server delete", claw_mcp_server_delete(fixture.server));
    }
    if (fixture.apps) {
        cleanup_step(&failed, "app service delete", claw_app_service_delete(fixture.apps));
    }
    if (fixture.registry_ready) {
        app_registry_deinit();
    }
    if (fixture.reference) {
        cleanup_step(&failed, "service ref delete", claw_service_ref_delete(fixture.reference));
    }
    if (fixture.discovery) {
        cleanup_step(&failed, "mdns delete", mcp_mdns_delete(fixture.discovery));
    }
    cleanup_step(&failed, "mdns still active", mcp_server_fake_mdns_active() ? ESP_ERR_INVALID_STATE : ESP_OK);
    if (fixture.unity_priority) {
        vTaskPrioritySet(NULL, fixture.unity_priority);
    }
    TEST_ASSERT_NULL_MESSAGE(failed, failed);
}

claw_lua_runtime_handle_t mcp_test_runtime(void)
{
    return s_fixture.runtime;
}

claw_app_service_handle_t mcp_test_apps(void)
{
    return s_fixture.apps;
}

claw_mcp_server_handle_t mcp_test_server(void)
{
    return s_fixture.server;
}

mcp_mdns_handle_t mcp_test_discovery(void)
{
    return s_fixture.discovery;
}

const char *mcp_test_data_root(void)
{
    return claw_test_runner_root();
}

const claw_execution_context_t *mcp_test_host(void)
{
    return &s_host;
}

void mcp_test_sleep_ms(unsigned ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
}

void mcp_test_run(const char *code, claw_lua_job_status_t expected)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, &request, &s_host, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, id, &s_host, MCP_TEST_JOB_TIMEOUT_MS, &result));
    TEST_ASSERT_EQUAL_MESSAGE(expected, result.status, result.json ? result.json : "");
    claw_lua_runtime_snapshot_free(&result);
}

void mcp_test_write_script(const char *name, const char *code)
{
    char path[MCP_TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/%s.lua", mcp_test_data_root(), name) < (int)sizeof(path));
    FILE *file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(file);
    bool written = fputs(code, file) >= 0;
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_TRUE(written);
}

cJSON *mcp_test_response_json(mcp_server_fake_response_t response, int status)
{
    TEST_ASSERT_EQUAL_MESSAGE(status, response.status, response.body ? response.body : "");
    cJSON *root = cJSON_Parse(response.body);
    free(response.body);
    TEST_ASSERT_NOT_NULL(root);
    return root;
}

void mcp_test_initialize(char token[MCP_SERVER_FAKE_SESSION_BYTES])
{
    mcp_server_fake_response_t response = mcp_server_fake_request(
                                              HTTP_POST, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"" MCP_TEST_PROTOCOL
                                              "\",\"capabilities\":{},\"clientInfo\":{\"name\":\"test\",\"version\":\"1\"}}}", NULL, NULL, NULL);
    TEST_ASSERT_EQUAL(MCP_TEST_TOKEN_CHARS, strlen(response.session));
    strcpy(token, response.session);
    cJSON *root = mcp_test_response_json(response, MCP_TEST_HTTP_OK);
    bool initialized = cJSON_GetObjectItem(root, "result") != NULL;
    cJSON_Delete(root);
    TEST_ASSERT_TRUE(initialized);
    response = mcp_server_fake_request(HTTP_POST, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}", token,
                                       MCP_TEST_PROTOCOL, NULL);
    free(response.body);
    TEST_ASSERT_EQUAL(MCP_TEST_HTTP_ACCEPTED, response.status);
}

void mcp_test_open_sessions(char first[MCP_SERVER_FAKE_SESSION_BYTES], char second[MCP_SERVER_FAKE_SESSION_BYTES])
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_mcp_server_start(s_fixture.server));
    mcp_test_initialize(first);
    mcp_test_initialize(second);
    TEST_ASSERT_NOT_EQUAL(0, strcmp(first, second));
}

mcp_server_fake_response_t mcp_test_call(const char *token, const char *name, const char *args)
{
    char *body = NULL;
    TEST_ASSERT(asprintf(&body, "{\"jsonrpc\":\"2.0\",\"id\":%u,\"method\":\"tools/call\",\"params\":{\"name\":\"%s\","
                         "\"arguments\":%s}}", ++s_fixture.request_id, name, args) > 0);
    mcp_server_fake_response_t response = mcp_server_fake_request(HTTP_POST, body, token, MCP_TEST_PROTOCOL, NULL);
    free(body);
    return response;
}

cJSON *mcp_test_object_call(const char *token, const char *name, cJSON *args)
{
    char *json = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    TEST_ASSERT_NOT_NULL(json);
    mcp_server_fake_response_t response = mcp_test_call(token, name, json);
    free(json);
    return mcp_test_response_json(response, MCP_TEST_HTTP_OK);
}

cJSON *mcp_test_id_call(const char *token, const char *name, const char *job_id)
{
    cJSON *args = cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(args, "job_id", job_id));
    return mcp_test_object_call(token, name, args);
}

cJSON *mcp_test_snapshot(cJSON *root)
{
    cJSON *value = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "structuredContent");
    TEST_ASSERT_NOT_NULL_MESSAGE(value, "missing structuredContent");
    return value;
}

bool mcp_test_is_tool_error(const cJSON *root)
{
    return cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "isError"));
}

cJSON *mcp_test_tool(const char *token, const char *name, cJSON *args, bool error)
{
    cJSON *root = mcp_test_object_call(token, name, args);
    bool has_result = cJSON_GetObjectItemCaseSensitive(root, "result") != NULL;
    bool failed = mcp_test_is_tool_error(root);
    cJSON *value = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "result"),
                                                                    "structuredContent"), true);
    cJSON_Delete(root);
    TEST_ASSERT_TRUE_MESSAGE(has_result, name);
    TEST_ASSERT_EQUAL_MESSAGE(error, failed, name);
    TEST_ASSERT_NOT_NULL_MESSAGE(value, name);
    return value;
}
