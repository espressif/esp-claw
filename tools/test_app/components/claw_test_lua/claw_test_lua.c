/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_lua.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_paths.h"
#include "claw_test_runner.h"
#include "esp_log.h"
#include "unity.h"

#define TEST_LUA_PATH_BYTES      256
#define TEST_LUA_DIR_MODE        0775
#define TEST_LUA_JOB_TIMEOUT_MS  20000
#define TEST_LUA_WAIT_SLACK_MS   1000
#define TEST_LUA_STOP_TIMEOUT_MS 5000
#define TEST_LUA_SCRIPT_DIR      "lua"
#define TEST_LUA_RESULTS_DIR     "lua_results"

static const char *TAG = "claw_test_lua";

typedef struct {
    claw_lua_runtime_handle_t runtime;
    claw_hw_registry_handle_t hw_registry;
    const claw_hw_resource_config_t *hw_resources; // Borrowed; the caller keeps it valid until end().
    size_t hw_resource_count;                      // Resources registered so far, unregistered again in end().
    char dir[TEST_LUA_PATH_BYTES];
    char results[TEST_LUA_PATH_BYTES];
} test_lua_fixture_t;

static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test"};
// Owned by the Unity task: created in setup, released in teardown.
static test_lua_fixture_t s_fixture;

static void join_root(char *out, const char *name)
{
    TEST_ASSERT(snprintf(out, TEST_LUA_PATH_BYTES, "%s/%s", claw_test_runner_root(), name) < TEST_LUA_PATH_BYTES);
}

static void create_hw_registry(const claw_hw_resource_config_t *resources, size_t count)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_create(&s_fixture.hw_registry));
    s_fixture.hw_resources = resources;
    for (size_t i = 0; i < count; ++i) {
        TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, claw_hw_registry_register(s_fixture.hw_registry, &resources[i], 1), resources[i].resource);
        s_fixture.hw_resource_count = i + 1;
    }
}

static esp_err_t delete_hw_registry(void)
{
    claw_hw_registry_handle_t registry = s_fixture.hw_registry;
    const claw_hw_resource_config_t *resources = s_fixture.hw_resources;
    size_t count = s_fixture.hw_resource_count;
    s_fixture.hw_registry = NULL;
    s_fixture.hw_resources = NULL;
    s_fixture.hw_resource_count = 0;
    if (!registry) {
        return ESP_OK;
    }
    // Job exit releases every claim before the runtime is deleted, so only registrations remain.
    esp_err_t first_err = ESP_OK;
    for (size_t i = 0; i < count; ++i) {
        esp_err_t err = claw_hw_registry_unregister(registry, &resources[i].resource, 1);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "unregister %s failed: %s", resources[i].resource, esp_err_to_name(err));
            first_err = first_err == ESP_OK ? err : first_err;
        }
    }
    esp_err_t err = claw_hw_registry_delete(registry);
    return first_err == ESP_OK ? err : first_err;
}

static void stage_script(const claw_test_lua_script_t *script)
{
    char path[TEST_LUA_PATH_BYTES];
    claw_test_lua_path(script->name, path, sizeof(path));
    // EMBED_TXTFILES appends a NUL that must not reach the Lua loader.
    size_t length = (size_t)(script->end - script->start);
    length -= length && !script->start[length - 1];
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    size_t written = fwrite(script->start, 1, length, file);
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(length, written);
}

void claw_test_lua_begin(const claw_test_lua_config_t *config)
{
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_NULL(s_fixture.runtime);
    TEST_ASSERT_NULL(s_fixture.hw_registry);
    join_root(s_fixture.dir, TEST_LUA_SCRIPT_DIR);
    join_root(s_fixture.results, TEST_LUA_RESULTS_DIR);
    TEST_ASSERT(mkdir(s_fixture.dir, TEST_LUA_DIR_MODE) == 0 || errno == EEXIST);
    for (size_t i = 0; i < config->script_count; ++i) {
        stage_script(&config->scripts[i]);
    }
    const char *root = claw_test_runner_root();
    // Modules resolve paths through claw_paths, so keep them aligned with the runtime's path policy.
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, root));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_SYSTEM, root));
    if (config->hw_resource_count) {
        create_hw_registry(config->hw_resources, config->hw_resource_count);
    }
    const claw_lua_runtime_config_t runtime_config = {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 4096,
        .max_vm_bytes = 512 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 4096,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = TEST_LUA_JOB_TIMEOUT_MS, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = root, .data_root = root, .results_dir = s_fixture.results, .hw_registry = s_fixture.hw_registry,
    };
    claw_lua_runtime_handle_t runtime = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&runtime_config, &runtime));
    // Publish before installing so teardown releases the runtime even if registration fails.
    s_fixture.runtime = runtime;
    if (config->install) {
        TEST_ASSERT_EQUAL(ESP_OK, config->install(runtime, config->install_ctx));
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(runtime));
}

esp_err_t claw_test_lua_end(void)
{
    // Clear the handle first so a failing delete cannot leak into the next case.
    claw_lua_runtime_handle_t runtime = s_fixture.runtime;
    s_fixture.runtime = NULL;
    esp_err_t err = ESP_OK;
    if (runtime) {
        claw_lua_runtime_stop(runtime, TEST_LUA_STOP_TIMEOUT_MS);
        err = claw_lua_runtime_delete(runtime);
    }
    // The runtime borrows the registry, so it goes last.
    esp_err_t registry_err = delete_hw_registry();
    return err == ESP_OK ? registry_err : err;
}

claw_lua_runtime_handle_t claw_test_lua_runtime(void)
{
    return s_fixture.runtime;
}

const claw_execution_context_t *claw_test_lua_context(void)
{
    return &s_context;
}

void claw_test_lua_path(const char *name, char *out, size_t size)
{
    TEST_ASSERT(snprintf(out, size, "%s/%s", s_fixture.dir, name) < (int)size);
}

void claw_test_lua_wait(const claw_lua_job_id_t id, claw_lua_job_status_t expected, const char *fragment)
{
    claw_lua_job_snapshot_t snapshot = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_fixture.runtime, id, &s_context,
                                                    TEST_LUA_JOB_TIMEOUT_MS + TEST_LUA_WAIT_SLACK_MS, &snapshot));
    bool matched = snapshot.status == expected && (!fragment || (snapshot.json && strstr(snapshot.json, fragment)));
    if (!matched) {
        printf("job %s: %s\n", id, snapshot.json ? snapshot.json : "(no result)");
    }
    claw_lua_runtime_snapshot_free(&snapshot);
    TEST_ASSERT_TRUE_MESSAGE(matched, fragment ? fragment : "unexpected job status");
}

static void expect_request(const claw_lua_request_t *request, claw_lua_job_status_t expected, const char *fragment)
{
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, request, &s_context, id));
    claw_test_lua_wait(id, expected, fragment);
}

void claw_test_lua_submit_code(const char *code, const char *args_json, claw_lua_job_id_t id)
{
    const claw_lua_request_t request = {.code = code, .args_json = args_json};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, &request, &s_context, id));
}

void claw_test_lua_expect_code(const char *code, const char *args_json, claw_lua_job_status_t expected, const char *fragment)
{
    const claw_lua_request_t request = {.code = code, .args_json = args_json};
    expect_request(&request, expected, fragment);
}

void claw_test_lua_expect_file(const char *name, const char *args_json, claw_lua_job_status_t expected, const char *fragment)
{
    char path[TEST_LUA_PATH_BYTES];
    claw_test_lua_path(name, path, sizeof(path));
    const claw_lua_request_t request = {.path = path, .args_json = args_json};
    expect_request(&request, expected, fragment);
}

void claw_test_lua_expect_operation(const char *code, claw_lua_approval_cb_t approval)
{
    const claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .approval_policy = CLAW_APPROVAL_ASK, .principal = "test"};
    const claw_lua_request_t request = {.code = code, .on_approval = approval};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, &request, &context, id));
    claw_test_lua_wait(id, CLAW_LUA_JOB_DONE, NULL);
}
