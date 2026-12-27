/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "claw_app_service.h"
#include "claw_lua_value.h"
#include "claw_paths.h"
#include "claw_test_runner.h"
#include "lua_module_app.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_thread.h"
#include "unity.h"

#define APP_TEST_PATH_BYTES      256
#define APP_TEST_DIR_MODE        0700
#define APP_TEST_JOB_TIMEOUT_MS  5000
#define APP_TEST_STOP_TIMEOUT_MS 5000
#define APP_TEST_UI_APP          "ipc_ui_test"
#define APP_TEST_PEER_APP        "ipc_peer_test"
#define APP_TEST_RULE            "ipc_test"
#define APP_TEST_EXAMPLE_APP     "hello_app"
#define APP_TEST_EXAMPLE_FILE    "app_project_example.lua"
#define APP_TEST_SYSTEM_APP      "system_test"
#define APP_TEST_REMOVE_SCRIPT(id) "local ok, err = require('app').remove('" id "'); return ok and 'removed' or err.code"

// Symbols come from target_add_binary_data() in main/CMakeLists.txt.
#define APP_TEST_EMBEDDED(symbol) extern const uint8_t _binary_##symbol##_start[], _binary_##symbol##_end[];
APP_TEST_EMBEDDED(ipc_foreground_launcher_json)
APP_TEST_EMBEDDED(ipc_foreground_main_lua)
APP_TEST_EMBEDDED(ipc_foreground_progress_lua)
APP_TEST_EMBEDDED(ipc_background_launcher_json)
APP_TEST_EMBEDDED(ipc_background_main_lua)
APP_TEST_EMBEDDED(app_project_example_lua)
APP_TEST_EMBEDDED(app_data_lua)
APP_TEST_EMBEDDED(data_contract_lua)

typedef struct {
    const char *path;
    const uint8_t *start;
    const uint8_t *end;
} app_test_file_t;

#define APP_TEST_FILE(path, symbol) {path, _binary_##symbol##_start, _binary_##symbol##_end}
static const app_test_file_t s_files[] = {
    APP_TEST_FILE("foreground/launcher.json", ipc_foreground_launcher_json),
    APP_TEST_FILE("foreground/main.lua", ipc_foreground_main_lua),
    APP_TEST_FILE("foreground/progress.lua", ipc_foreground_progress_lua),
    APP_TEST_FILE("background/launcher.json", ipc_background_launcher_json),
    APP_TEST_FILE("background/main.lua", ipc_background_main_lua),
    APP_TEST_FILE(APP_TEST_EXAMPLE_FILE, app_project_example_lua),
    APP_TEST_FILE("app_data.lua", app_data_lua),
};

typedef struct {
    claw_lua_runtime_handle_t runtime;
    claw_app_service_handle_t apps;
    bool registry_ready;
    char apps_root[APP_TEST_PATH_BYTES];
    char results_dir[APP_TEST_PATH_BYTES];
} app_test_fixture_t;

static const claw_execution_context_t s_launch = {.source = CLAW_EXECUTION_SERVICE, .principal = "test-launcher"};
static const claw_execution_context_t s_native = {.source = CLAW_EXECUTION_ROUTER, .principal = "ipc-test-native"};
static const claw_execution_context_t s_agent = {.source = CLAW_EXECUTION_MODEL, .approval_policy = CLAW_APPROVAL_ASK, .principal = "test-agent"};
static app_test_fixture_t s_fixture;

static void join_path(char *out, const char *root, const char *name)
{
    TEST_ASSERT(snprintf(out, APP_TEST_PATH_BYTES, "%s/%s", root, name) < APP_TEST_PATH_BYTES);
}

static void make_dir(const char *root, const char *name)
{
    char path[APP_TEST_PATH_BYTES];
    join_path(path, root, name);
    TEST_ASSERT_EQUAL(0, mkdir(path, APP_TEST_DIR_MODE));
}

static void write_file(const char *root, const app_test_file_t *file)
{
    char path[APP_TEST_PATH_BYTES];
    join_path(path, root, file->path);
    FILE *out = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(out, path);
    size_t size = (size_t)(file->end - file->start);
    size_t written = fwrite(file->start, 1, size, out);
    TEST_ASSERT_EQUAL(0, fclose(out));
    TEST_ASSERT_EQUAL(size, written);
}

static void install_fixture(const char *dir, const char *app_id)
{
    char stage[APP_TEST_PATH_BYTES];
    join_path(stage, claw_test_runner_root(), dir);
    app_registry_install_result_t result;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_install(s_fixture.apps, &(app_registry_install_config_t) {
        .app_id = app_id, .source_directory = stage
    }, &result));
}

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    memset(&s_fixture, 0, sizeof(s_fixture));
    join_path(s_fixture.apps_root, root, "apps");
    join_path(s_fixture.results_dir, root, "results");
    make_dir(root, "apps");
    make_dir(root, "foreground");
    make_dir(root, "background");
    for (size_t i = 0; i < sizeof(s_files) / sizeof(s_files[0]); ++i) {
        write_file(root, &s_files[i]);
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, root));
    const claw_lua_runtime_config_t config = {
        .max_jobs = 16, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 65536, .max_inline_result_bytes = 4096, .log_bytes = 256, .result_storage_bytes = 131072,
        .result_ttl_seconds = 600, .default_timeout_ms = APP_TEST_JOB_TIMEOUT_MS, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .system_root = "/system", .data_root = root, .results_dir = s_fixture.results_dir,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_init());
    s_fixture.registry_ready = true;
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_add_directory(s_fixture.apps_root));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_reload());
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_create(&(claw_app_service_config_t) {
        .runtime = s_fixture.runtime
    }, &s_fixture.apps));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_runtime_register(s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_storage_register(s_fixture.runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_add_package_path(s_fixture.runtime, root));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_thread_register(s_fixture.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_app_register(s_fixture.runtime, s_fixture.apps));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fixture.runtime, "json", claw_lua_json_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_fixture.runtime));
    install_fixture("foreground", APP_TEST_UI_APP);
    install_fixture("background", APP_TEST_PEER_APP);
}

void claw_test_case_teardown(void)
{
    // Run every step even after a failure: the App registry is process wide and must not leak into the next case.
    app_test_fixture_t fixture = s_fixture;
    memset(&s_fixture, 0, sizeof(s_fixture));
    esp_err_t err = ESP_OK;
    if (fixture.runtime) {
        claw_lua_runtime_stop(fixture.runtime, APP_TEST_STOP_TIMEOUT_MS);
        err = claw_lua_runtime_delete(fixture.runtime);
    }
    if (fixture.apps) {
        esp_err_t deleted = claw_app_service_delete(fixture.apps);
        err = err == ESP_OK ? deleted : err;
    }
    if (fixture.registry_ready) {
        app_registry_deinit();
    }
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

static void assert_job_status_for(const char *id, const claw_execution_context_t *context, claw_lua_job_status_t expected)
{
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, id, context, APP_TEST_JOB_TIMEOUT_MS, &result));
    bool matched = result.status == expected;
    if (!matched) {
        printf("App job %s: %s\n", id, result.json ? result.json : "");
    }
    claw_lua_runtime_snapshot_free(&result);
    TEST_ASSERT_TRUE(matched);
}

static void assert_job_status(const char *id, claw_lua_job_status_t expected)
{
    assert_job_status_for(id, &s_launch, expected);
}

static void assert_job_value(const claw_lua_request_t *request, const claw_execution_context_t *context, const char *fragment)
{
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, request, context, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, id, context, APP_TEST_JOB_TIMEOUT_MS, &result));
    bool found = result.json && strstr(result.json, fragment);
    if (!found) {
        printf("App job %s: %s\n", id, result.json ? result.json : "");
    }
    claw_lua_runtime_snapshot_free(&result);
    TEST_ASSERT_TRUE(found);
}

static void assert_result(const claw_app_command_source_t *source, const char *command, const char *fragment)
{
    char *value = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_command_result(s_fixture.apps, source, command, &value));
    bool found = strstr(value, fragment) != NULL;
    TEST_ASSERT_TRUE_MESSAGE(found, value);
    free(value);
}

TEST_CASE("App data follows the manifest across reinstalls and recovers interrupted saves", "[app][data]")
{
    const claw_lua_request_t request = {
        .code = "local _, err = require('app_data').load(); return err.code",
    };
    assert_job_value(&request, &s_agent, "\"not_app\"");

    static const char manifest[] = "{\"schema_version\":1,\"id\":\"data_test\",\"entry\":\"main.lua\"}";
    const app_test_file_t entry = APP_TEST_FILE("main.lua", data_contract_lua);
    const char *root = claw_test_runner_root();
    char stage[APP_TEST_PATH_BYTES];
    join_path(stage, root, "data_test");
    for (int first = 1; first >= 0; --first) {
        make_dir(root, "data_test");
        write_file(stage, &(app_test_file_t) {
            "launcher.json", (const uint8_t *)manifest, (const uint8_t *)manifest + strlen(manifest)
        });
        write_file(stage, &entry);
        install_fixture("data_test", "data_test");
        claw_lua_job_id_t job;
        const char *args = first ? "{\"first\":true,\"app_id\":\"other\"}" : "{}";
        TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, "data_test", args, CLAW_APP_START_STRICT, &s_launch, job));
        assert_job_status(job, CLAW_LUA_JOB_DONE);
        TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_remove(s_fixture.apps, "data_test", NULL));
    }
}

TEST_CASE("app commands follow manifest allowlists and reply to the sender", "[app][ipc]")
{
    claw_app_command_source_t source = {.host = &s_native, .rule = "wrong"};
    claw_lua_job_id_t ui, peer;
    claw_app_command_id_t command;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, NULL, CLAW_APP_START_STRICT, &s_launch, ui));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_ALLOWED, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping",
                                                                         "{}", command));
    source.rule = APP_TEST_RULE;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping",
                                                            "{\"origin\":\"router\"}", command));
    // The background peer sends its own ping App-to-App and waits for the reply.
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_PEER_APP, NULL, CLAW_APP_START_STRICT, &s_launch, peer));
    assert_job_status(ui, CLAW_LUA_JOB_DONE);
    assert_job_status(peer, CLAW_LUA_JOB_DONE);
    char *value = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_command_result(s_fixture.apps, &source, command, &value));
    bool replied = strstr(value, "\"replied\"") && strstr(value, "\"router\"");
    TEST_ASSERT_TRUE_MESSAGE(replied, value);
    free(value);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping",
                                                                       "{}", NULL));
}

TEST_CASE("repeated Launcher selections reuse the App until it exits", "[app]")
{
    claw_lua_job_id_t initial, repeated, reopened;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, NULL, CLAW_APP_START_REUSE_OR_REPLACE, &s_launch, initial));
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, NULL, CLAW_APP_START_REUSE_OR_REPLACE, &s_launch, repeated));
    TEST_ASSERT_EQUAL_STRING(initial, repeated);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, initial, &s_launch, NULL));
    assert_job_status(initial, CLAW_LUA_JOB_STOPPED);

    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, NULL, CLAW_APP_START_REUSE_OR_REPLACE, &s_launch, reopened));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(initial, reopened));
}

TEST_CASE("app commands are bounded per instance and settle when it ends", "[app][ipc]")
{
    const claw_app_command_source_t source = {.host = &s_native, .rule = APP_TEST_RULE};
    const claw_execution_context_t other = {.source = CLAW_EXECUTION_MCP, .principal = "other-mcp", .session_id = 41};
    claw_lua_job_id_t ui, second;
    claw_app_command_id_t command;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, "{\"hold\":true}", CLAW_APP_START_STRICT, &s_launch,
                                                     ui));
    TEST_ASSERT_EQUAL(CLAW_LUA_ERR_BUSY, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, NULL, CLAW_APP_START_STRICT, &s_launch,
                                                                second));
    TEST_ASSERT_EQUAL(CLAW_LUA_ERR_BUSY, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, NULL, CLAW_APP_START_REPLACE, &other, second));
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping", "{}", command));
    for (unsigned n = 1; n < CLAW_IPC_DEFAULT_DEPTH; ++n) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping", "{}", NULL));
    }
    TEST_ASSERT_EQUAL(CLAW_LUA_ERR_BUSY, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping", "{}",
                                                                       NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, ui, &s_launch, NULL));
    assert_job_status(ui, CLAW_LUA_JOB_STOPPED);

    // Commands queued for an ended instance are not delivered to its replacement.
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, "{\"consume_without_reply\":true}", CLAW_APP_START_REPLACE,
                                                     &s_launch, ui));
    assert_result(&source, command, "not_delivered");
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_send_command(s_fixture.apps, &source, APP_TEST_UI_APP, "ping", "{}", command));
    assert_job_status(ui, CLAW_LUA_JOB_DONE);
    // A command consumed without a reply settles as unknown once its receiver ends.
    assert_result(&source, command, "unknown");
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_remove(s_fixture.apps, APP_TEST_UI_APP, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_remove(s_fixture.apps, APP_TEST_PEER_APP, NULL));
}

static esp_err_t approve_remove(const char *api, const char *args, void *ctx)
{
    return api && !strcmp(api, "app.remove") && args && !strcmp(args, "{\"app_id\":\"" APP_TEST_PEER_APP "\"}") ? ESP_OK : ESP_FAIL;
}

TEST_CASE("agent removal asks for approval only when the App can be removed", "[app][approval]")
{
    char system_root[APP_TEST_PATH_BYTES], system_app[APP_TEST_PATH_BYTES];
    make_dir(claw_test_runner_root(), "system_apps");
    join_path(system_root, claw_test_runner_root(), "system_apps");
    make_dir(system_root, APP_TEST_SYSTEM_APP);
    join_path(system_app, system_root, APP_TEST_SYSTEM_APP);
    static const char manifest[] = "{\"schema_version\":1,\"id\":\"" APP_TEST_SYSTEM_APP "\",\"display_name\":\"System Test\","
                                   "\"run_mode\":\"background\",\"entry\":\"main.lua\"}";
    static const char entry[] = "return true";
    write_file(system_app, &(app_test_file_t) {
        "launcher.json", (const uint8_t *)manifest, (const uint8_t *)manifest + strlen(manifest)
    });
    write_file(system_app, &(app_test_file_t) {
        "main.lua", (const uint8_t *)entry, (const uint8_t *)entry + strlen(entry)
    });
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_add_directory(system_root));
    TEST_ASSERT_EQUAL(ESP_OK, app_registry_reload());

    claw_lua_request_t request = {.code = APP_TEST_REMOVE_SCRIPT(APP_TEST_SYSTEM_APP)};
    assert_job_value(&request, &s_agent, "readonly_app");
    request.code = APP_TEST_REMOVE_SCRIPT(APP_TEST_PEER_APP);
    assert_job_value(&request, &s_agent, "approval_unavailable");
    request.on_approval = approve_remove;
    assert_job_value(&request, &s_agent, "removed");
}

TEST_CASE("app_project_example template publishes as a valid package", "[app][example]")
{
    char app_dir[APP_TEST_PATH_BYTES], example[APP_TEST_PATH_BYTES], args[2 * APP_TEST_PATH_BYTES];
    make_dir(s_fixture.apps_root, APP_TEST_EXAMPLE_APP);
    join_path(app_dir, s_fixture.apps_root, APP_TEST_EXAMPLE_APP);
    make_dir(app_dir, "scripts");
    join_path(example, claw_test_runner_root(), APP_TEST_EXAMPLE_FILE);
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"example\":\"%s\",\"apps\":\"%s\"}", example, s_fixture.apps_root) < (int)sizeof(args));
    const claw_lua_request_t request = {
        .code = "local package = dofile(args.example)\n"
        "assert(package.app_id == '" APP_TEST_EXAMPLE_APP "')\n"
        "for name, content in pairs(package.files) do\n"
        "    local file <close> = assert(io.open(args.apps .. '/' .. package.app_id .. '/' .. name, 'wb'))\n"
        "    assert(file:write(content))\n"
        "end\n"
        "return assert(require('app').publish(package.app_id))",
        .args_json = args,
    };
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, &request, &s_launch, id));
    assert_job_status(id, CLAW_LUA_JOB_DONE);
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_remove(s_fixture.apps, APP_TEST_EXAMPLE_APP, NULL));
}

TEST_CASE("agent can start, switch and stop desktop Apps cleanly", "[app][desktop]")
{
    const claw_execution_context_t *desktop = claw_app_service_desktop_context();
    const claw_execution_context_t mcp = {.source = CLAW_EXECUTION_MCP, .principal = "desktop-mcp", .session_id = 51};

    claw_lua_request_t agent_start = {
        .code = "local app = require('app')\n"
        "local s = assert(app.start('" APP_TEST_UI_APP "', {args = {hold = true}}))\n"
        "assert(s.status == 'accepted' and s.app_id == '" APP_TEST_UI_APP "')\n"
        "local list = assert(app.list())\n"
        "local seen = {}\n"
        "for _, item in ipairs(list) do seen[item.app_id] = item.running end\n"
        "assert(seen['" APP_TEST_UI_APP "'] == true and seen['" APP_TEST_PEER_APP "'] == false)\n"
        "local ok, err = app.start('" APP_TEST_UI_APP "', {replace = false})\n"
        "assert(not ok and err.code == 'busy')\n"
        "return 'ok'",
    };
    assert_job_value(&agent_start, &s_agent, "\"ok\"");

    // Touch Launcher can seamlessly replace an Agent-started foreground App.
    claw_lua_job_id_t launcher_job, mcp_job;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, "{\"hold\":true}", CLAW_APP_START_REPLACE, desktop,
                                                     launcher_job));

    // Agent default replace=true switches away from the Launcher-started App, then app.stop() clears it.
    claw_lua_request_t agent_switch_stop = {
        .code = "local app = require('app')\n"
        "local s = assert(app.start('" APP_TEST_UI_APP "', {args = {hold = true}}))\n"
        "assert(s.status == 'accepted')\n"
        "local stopped = assert(app.stop())\n"
        "assert(stopped.app_id == '" APP_TEST_UI_APP "' and stopped.status == 'stopping')\n"
        "return s.job_id",
    };
    claw_lua_job_id_t call_id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_fixture.runtime, &agent_switch_stop, &s_agent, call_id));
    claw_lua_job_snapshot_t snap = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_fixture.runtime, CLAW_LUA_JOB_BY_ID, call_id, &s_agent, APP_TEST_JOB_TIMEOUT_MS, &snap));
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, snap.status);
    char job_id[CLAW_LUA_JOB_ID_SIZE];
    cJSON *parsed = cJSON_Parse(snap.json ? snap.json : "{}");
    const char *val = parsed ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(parsed, "value")) : NULL;
    TEST_ASSERT_NOT_NULL(val);
    snprintf(job_id, sizeof(job_id), "%s", val);
    cJSON_Delete(parsed);
    claw_lua_runtime_snapshot_free(&snap);

    assert_job_status_for(launcher_job, desktop, CLAW_LUA_JOB_STOPPED);
    assert_job_status_for(job_id, desktop, CLAW_LUA_JOB_STOPPED);

    claw_lua_request_t agent_stop_idle = {
        .code = "local ok, err = require('app').stop(); return ok and 'ok' or err.code",
    };
    assert_job_value(&agent_stop_idle, &s_agent, "\"not_running\"");

    // MCP scripts cannot call desktop App helpers, and Agent cannot stop an MCP-owned App.
    claw_lua_request_t mcp_denied = {
        .code = "local ok, err = require('app').start('" APP_TEST_UI_APP "'); return ok and 'ok' or err.code",
    };
    assert_job_value(&mcp_denied, &mcp, "\"denied\"");

    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, APP_TEST_UI_APP, "{\"hold\":true}", CLAW_APP_START_STRICT, &mcp,
                                                     mcp_job));
    claw_lua_request_t cross_owner_stop = {
        .code = "local ok, err = require('app').stop('" APP_TEST_UI_APP "'); return ok and 'ok' or err.code",
    };
    assert_job_value(&cross_owner_stop, &s_agent, "\"denied\"");

    char stopped_id[64];
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_stop(s_fixture.apps, APP_TEST_UI_APP, &mcp, stopped_id, sizeof(stopped_id)));
    TEST_ASSERT_EQUAL_STRING(APP_TEST_UI_APP, stopped_id);
    assert_job_status_for(mcp_job, &mcp, CLAW_LUA_JOB_STOPPED);

    // Agent can inspect failed desktop App jobs with app.status(job_id); running Apps and MCP scripts get denied.
    const char *fail_app = "fail_status_test";
    char fail_dir[APP_TEST_PATH_BYTES];
    make_dir(s_fixture.apps_root, fail_app);
    join_path(fail_dir, s_fixture.apps_root, fail_app);
    static const char fail_manifest[] = "{\"schema_version\":1,\"id\":\"fail_status_test\",\"display_name\":\"Fail Test\",\"entry\":\"main.lua\"}";
    static const char fail_entry[] = "error('boom_status_err')";
    write_file(fail_dir, &(app_test_file_t) {
        "launcher.json", (const uint8_t *)fail_manifest, (const uint8_t *)fail_manifest + strlen(fail_manifest)
    });
    write_file(fail_dir, &(app_test_file_t) {
        "main.lua", (const uint8_t *)fail_entry, (const uint8_t *)fail_entry + strlen(fail_entry)
    });
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_publish(s_fixture.apps, fail_app));

    claw_lua_request_t agent_status_check = {
        .code = "local app = require('app')\n"
        "local s = assert(app.start('fail_status_test'))\n"
        "local st\n"
        "for _ = 1, 50 do\n"
        "    st = assert(app.status(s.job_id))\n"
        "    if st.status ~= 'queued' and st.status ~= 'running' then break end\n"
        "    require('thread').ipc.wait({'cancel'}, 20)\n"
        "end\n"
        "assert(st.status == 'failed' and st.error and type(st.error.message) == 'string' and st.error.message:find('boom_status_err', 1, true))\n"
        "local ok, err = app.status('missing_job')\n"
        "assert(not ok and err.code == 'not_found')\n"
        "return 'ok'",
    };
    assert_job_value(&agent_status_check, &s_agent, "\"ok\"");

    claw_lua_request_t mcp_status_denied = {
        .code = "local ok, err = require('app').status('any_job'); return ok and 'ok' or err.code",
    };
    assert_job_value(&mcp_status_denied, &mcp, "\"denied\"");

    const char *denied_app = "status_denied_test";
    char denied_dir[APP_TEST_PATH_BYTES];
    make_dir(s_fixture.apps_root, denied_app);
    join_path(denied_dir, s_fixture.apps_root, denied_app);
    static const char denied_manifest[] = "{\"schema_version\":1,\"id\":\"status_denied_test\",\"display_name\":\"Denied Test\",\"entry\":\"main.lua\"}";
    static const char denied_entry[] = "local ok, err = require('app').status('any_job'); assert(not ok and err.code == 'denied'); return 'denied_ok'";
    write_file(denied_dir, &(app_test_file_t) {
        "launcher.json", (const uint8_t *)denied_manifest, (const uint8_t *)denied_manifest + strlen(denied_manifest)
    });
    write_file(denied_dir, &(app_test_file_t) {
        "main.lua", (const uint8_t *)denied_entry, (const uint8_t *)denied_entry + strlen(denied_entry)
    });
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_publish(s_fixture.apps, denied_app));
    claw_lua_job_id_t denied_job;
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_start(s_fixture.apps, denied_app, NULL, CLAW_APP_START_REPLACE, desktop, denied_job));
    assert_job_status_for(denied_job, desktop, CLAW_LUA_JOB_DONE);

    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_remove(s_fixture.apps, fail_app, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_app_service_remove(s_fixture.apps, denied_app, NULL));
}
