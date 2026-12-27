/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>

#include "claw_hw_registry.h"
#include "claw_paths.h"
#include "claw_restart.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_json.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_system.h"
#include "lua_module_time.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(agent_test_lua);
CLAW_TEST_LUA_EMBEDDED(arg_schema_lua);
CLAW_TEST_LUA_EMBEDDED(sh_lua);
CLAW_TEST_LUA_EMBEDDED(core_lua);
CLAW_TEST_LUA_EMBEDDED(files_lua);
CLAW_TEST_LUA_EMBEDDED(text_lua);
CLAW_TEST_LUA_EMBEDDED(system_lua);
CLAW_TEST_LUA_EMBEDDED(net_lua);
CLAW_TEST_LUA_EMBEDDED(runtime_preflight_lua);
CLAW_TEST_LUA_EMBEDDED(development_suite_lua);

// The bundled libraries sit next to the entry script, which is the first package.path entry.
static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("agent_test.lua", agent_test_lua),
    CLAW_TEST_LUA_SCRIPT("arg_schema.lua", arg_schema_lua),
    CLAW_TEST_LUA_SCRIPT("runtime_preflight.lua", runtime_preflight_lua),
};

static esp_err_t fixed_space(void *ctx, uint64_t *total_bytes, uint64_t *free_bytes)
{
    (void)ctx;
    *total_bytes = 0x200000000ULL;
    *free_bytes = 0x80000000ULL;
    return ESP_OK;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_json_register(runtime);
    return err == ESP_OK ? lua_module_runtime_register(runtime) : err;
}

void claw_test_case_setup(void)
{
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

static void start_basic_fixture(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install,
    };
    claw_test_lua_begin(&config);
}

static void write_script(const char *dir, const char *name, const char *start, const char *end)
{
    char path[256];
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/%s", dir, name) < (int)sizeof(path));
    size_t length = (size_t)(end - start);
    length -= length && !start[length - 1];
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    size_t written = fwrite(start, 1, length, file);
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(length, written);
}

TEST_CASE("runtime checks syntax, runs agent_test cases and lists modules", "[runtime]")
{
    start_basic_fixture();
    claw_test_lua_expect_file("runtime_preflight.lua", NULL, CLAW_LUA_JOB_DONE, "\"passed\":2");
}

TEST_CASE("runtime context reports the caller identity without a script path for inline code", "[runtime]")
{
    start_basic_fixture();
    claw_test_lua_expect_code("local c = require('runtime').context()\n"
                              "assert(c.principal == 'test' and c.source == 'service' and c.script_path == nil)\n"
                              "assert(type(c.job_id) == 'string' and c.max_inline_result_bytes > 0)\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("runtime command_module sh, hardware resources, module discovery and os.execute/io.popen work together", "[runtime]")
{
    const char *root = claw_test_runner_root();
    char lua_dir[256];
    char sh_dir[256];
    char results_dir[256];
    char builtin_lib_dir[256];
    TEST_ASSERT(snprintf(lua_dir, sizeof(lua_dir), "%s/lua", root) < (int)sizeof(lua_dir));
    TEST_ASSERT(snprintf(builtin_lib_dir, sizeof(builtin_lib_dir), "%s/scripts/builtin/lib", root) < (int)sizeof(builtin_lib_dir));
    TEST_ASSERT(snprintf(sh_dir, sizeof(sh_dir), "%s/sh", lua_dir) < (int)sizeof(sh_dir));
    TEST_ASSERT(snprintf(results_dir, sizeof(results_dir), "%s/results", root) < (int)sizeof(results_dir));
    TEST_ASSERT(mkdir(lua_dir, 0775) == 0 || errno == EEXIST);
    TEST_ASSERT(mkdir(sh_dir, 0775) == 0 || errno == EEXIST);

    write_script(lua_dir, "agent_test.lua", agent_test_lua_start, agent_test_lua_end);
    write_script(lua_dir, "arg_schema.lua", arg_schema_lua_start, arg_schema_lua_end);
    write_script(lua_dir, "sh.lua", sh_lua_start, sh_lua_end);
    write_script(sh_dir, "core.lua", core_lua_start, core_lua_end);
    write_script(sh_dir, "files.lua", files_lua_start, files_lua_end);
    write_script(sh_dir, "text.lua", text_lua_start, text_lua_end);
    write_script(sh_dir, "system.lua", system_lua_start, system_lua_end);
    write_script(sh_dir, "net.lua", net_lua_start, net_lua_end);
    write_script(lua_dir, "development_suite.lua", development_suite_lua_start, development_suite_lua_end);

    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, root));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_SYSTEM, root));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set_space_provider(CLAW_PATH_DATA, fixed_space, NULL));

    claw_hw_registry_handle_t hardware = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_create(&hardware));
    const claw_hw_resource_config_t resources[] = {
        {.resource = "device:test-screen", .policy = CLAW_HW_EXCLUSIVE},
        {.resource = "device:test-bus", .policy = CLAW_HW_SHARED},
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_register(hardware, resources, 2));
    const char *keys[] = {"device:test-screen", "device:test-bus"};
    const claw_hw_claim_config_t claim = {.owner = "lua/job/1111111111111111", .resources = keys, .resource_count = 2};
    claw_hw_claim_id_t claim_id = 0;
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_claim(hardware, &claim, &claim_id));

    claw_restart_handle_t restart = NULL;
    const claw_restart_config_t restart_config = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_restart_create(&restart_config, &restart));

    const claw_lua_runtime_config_t config = {
        .max_jobs = 8,
        .max_concurrent = 4,
        .max_script_bytes = 65536,
        .max_args_bytes = 4096,
        .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 65536,
        .max_inline_result_bytes = 4096,
        .log_bytes = 4096,
        .result_storage_bytes = 65536,
        .result_ttl_seconds = 60,
        .default_timeout_ms = 20000,
        .max_nested_depth = 4,
        .task_stack_bytes = 16384,
        .system_root = root,
        .data_root = root,
        .results_dir = results_dir,
        .command_module = "sh",
        .hw_registry = hardware,
    };
    claw_lua_runtime_handle_t runtime = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_json_register(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_runtime_register(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_storage_register(runtime, NULL));
    const lua_module_system_config_t system_config = {.restart = restart};
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_system_register(runtime, &system_config));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_time_register(runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_add_package_path(runtime, lua_dir));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_add_package_path(runtime, builtin_lib_dir));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(runtime));

    char script_path[256];
    TEST_ASSERT(snprintf(script_path, sizeof(script_path), "%s/development_suite.lua", lua_dir) < (int)sizeof(script_path));
    const claw_execution_context_t context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test", .approval_policy = CLAW_APPROVAL_ALLOW};
    const claw_lua_request_t request = {.path = script_path};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &context, id));
    claw_lua_job_snapshot_t snapshot = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, &context, 21000, &snapshot));
    if (snapshot.status != CLAW_LUA_JOB_DONE) {
        printf("development_suite failed: %s\n", snapshot.json ? snapshot.json : "(none)");
    }
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, snapshot.status);
    claw_lua_runtime_snapshot_free(&snapshot);

    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(runtime, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_restart_delete(restart));
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_release(hardware, claim_id));
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_unregister(hardware, keys, 2));
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_delete(hardware));
}
