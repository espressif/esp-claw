/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native callbacks exercise owned argv, explicit streams and runtime cleanup boundaries.
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lua_module_cli.h"
#include "claw_lua_value.h"
#include "claw_paths.h"
static const char *roots[CLAW_PATH_ROOT_MAX];
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

static atomic_bool paused, started;
static FILE *normal_stdout;
static const claw_execution_context_t context = {
    .source = CLAW_EXECUTION_MODEL, .principal = "cli-test", .session_id = 123
};
static int echo(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)ctx;
    assert(stdout == normal_stdout);
    assert(lua_cli_call_context(call)->session_id == 123);
    for (int i = 1; i < argc; ++i) {
        fprintf(lua_cli_call_output(call), "[%s]", argv[i]);
    }
    return 0;
}

static int large(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argc;
    (void)argv;
    (void)ctx;
    for (unsigned i = 0; i < 100 && !lua_cli_call_stop_requested(call); ++i) {
        fputs("搜索", lua_cli_call_output(call));
    }
    return 0;
}

static int fail(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argc;
    (void)argv;
    (void)ctx;
    fputs("details", lua_cli_call_output(call));
    return 7;
}

static int binary(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argc;
    (void)argv;
    (void)ctx;
    const char bytes[] = {0, (char)0xff, 1};
    fwrite(bytes, 1, sizeof(bytes), lua_cli_call_output(call));
    return 0;
}

static int blocking(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argc;
    (void)argv;
    (void)ctx;
    atomic_store(&started, true);
    while (atomic_load(&paused) && !lua_cli_call_stop_requested(call)) {
        usleep(1000);
    }
    return 0;
}

static char *run(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status)
{
    claw_lua_request_t request = {.code = code};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    claw_lua_job_snapshot_t result = {0};
    assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
    if (result.status != status) {
        fprintf(stderr, "Unexpected CLI result: %s\n", result.json);
    }
    assert(result.status == status);
    char *json = result.json;
    result.json = NULL;
    claw_lua_runtime_snapshot_free(&result);
    return json;
}

static int nested(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argc;
    (void)argv;
    char *json = run(ctx, "return require('cli').run('echo nested')", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "busy"));
    free(json);
    fputs("nested blocked", lua_cli_call_output(call));
    return 0;
}

static void check(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status,
                  const char *fragment)
{
    char *json = run(runtime, code, status);
    if (!strstr(json, fragment)) {
        fprintf(stderr, "Missing %s in %s\n", fragment, json);
    }
    assert(strstr(json, fragment));
    free(json);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    normal_stdout = stdout;
    char *data, *system, *results;
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700);
    mkdir(system, 0700);
    roots[CLAW_PATH_DATA] = data;
    roots[CLAW_PATH_SYSTEM] = system;
    claw_lua_runtime_config_t config = {.max_jobs = 8,
                                        .max_concurrent = 3,
                                        .max_script_bytes = 65536,
                                        .max_args_bytes = 65536,
                                        .max_vm_bytes = 48 * 1024,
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
                                        .results_dir = results
                                       };
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    lua_cli_handle_t module;
    lua_cli_config_t limits = {.max_commands = 64, .max_output_bytes = 32};
    assert(lua_module_cli_register(runtime, &limits, &module) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    check(runtime, "return require('cli').commands()", CLAW_LUA_JOB_DONE, "\"value\":[]");
    const lua_cli_command_t commands[] = {
        {.name = "echo", .description = "Echo arguments", .usage = "echo ...", .execute = echo},
        {.name = "large", .description = "Too much output", .usage = "large", .execute = large},
        {.name = "fail", .description = "Nonzero exit", .usage = "fail", .execute = fail},
        {.name = "binary", .description = "Binary output", .usage = "binary", .execute = binary},
        {.name = "block", .description = "Wait cooperatively", .usage = "block", .execute = blocking},
        {.name = "nested", .description = "Reentrant call", .usage = "nested", .execute = nested, .user_ctx = runtime}
    };
    for (unsigned i = 0; i < sizeof(commands) / sizeof(*commands); ++i) {
        assert(lua_cli_register_command(module, &commands[i]) == ESP_OK);
    }
    assert(lua_cli_register_command(module, &commands[0]) == ESP_ERR_INVALID_STATE);
    check(runtime, "return require('cli').run([[echo a 'b c' \"\" x\\ y]])", CLAW_LUA_JOB_DONE, "[a][b c][][x y]");
    check(runtime, "return require('cli').run('echo ; denied')", CLAW_LUA_JOB_DONE, "[;][denied]");
    check(runtime, "return require('cli').run('denied')", CLAW_LUA_JOB_FAILED, "command_denied");
    check(runtime, "return require('cli').run([[echo 'open]])", CLAW_LUA_JOB_FAILED, "invalid_command");
    check(runtime, "return require('cli').run([[echo trailing\\]])", CLAW_LUA_JOB_FAILED, "invalid_command");
    check(runtime, "return require('cli').run('echo '..string.rep('x ',16))", CLAW_LUA_JOB_FAILED, "invalid_command");
    check(runtime, "return require('cli').run('fail')", CLAW_LUA_JOB_FAILED, "\"exit_code\":7");
    check(
        runtime,
        "local r,e=require('cli').run('large');assert(not r and e.truncated and e.stdout_encoding=='base64');return e",
        CLAW_LUA_JOB_DONE, "output_too_large");
    check(runtime, "return require('cli').run('binary')", CLAW_LUA_JOB_DONE, "AP8B");
    check(runtime, "return require('cli').run('nested')", CLAW_LUA_JOB_DONE, "nested blocked");
    for (int cancel = 0; cancel < 2; ++cancel) {
        atomic_store(&paused, true);
        atomic_store(&started, false);
        claw_lua_request_t request = {
            .code = "return require('cli').run('block')", .timeout_ms = cancel ? 5000 : 50, .timeout_set = true
        };
        claw_lua_job_id_t id;
        assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
        for (unsigned i = 0; i < 3000 && !atomic_load(&started); ++i) {
            usleep(1000);
        }
        assert(atomic_load(&started));
        check(runtime, "return require('cli').run('echo blocked')", CLAW_LUA_JOB_FAILED, "busy");
        if (cancel) {
            assert(claw_lua_runtime_cancel(runtime, id, &context) == ESP_OK);
        }
        claw_lua_job_snapshot_t result = {0};
        assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
        assert(result.status == (cancel ? CLAW_LUA_JOB_STOPPED : CLAW_LUA_JOB_TIMEOUT));
        claw_lua_runtime_snapshot_free(&result);
        atomic_store(&paused, false);
    }
    for (unsigned i = 6; i < 64; ++i) {
        char name[16], description[500];
        snprintf(name, sizeof(name), "command%u", i);
        memset(description, 'a' + i % 26, sizeof(description) - 1);
        description[499] = 0;
        snprintf(description, 12, "command%03u-", i);
        description[strlen(description)] = 'x';
        lua_cli_command_t command = {.name = name, .description = description, .usage = name, .execute = echo};
        assert(lua_cli_register_command(module, &command) == ESP_OK);
    }
    check(runtime, "return require('cli').commands()", CLAW_LUA_JOB_FAILED, "memory");
    check(runtime, "return require('cli').run('echo recovered')", CLAW_LUA_JOB_DONE, "[recovered]");
    assert(stdout == normal_stdout);
    assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    free(data);
    free(system);
    free(results);
    puts("CLI tests passed");
    return 0;
}
