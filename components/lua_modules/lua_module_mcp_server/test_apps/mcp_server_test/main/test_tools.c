/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mcp_server_test.h"
#include "unity.h"

#define MCP_TEST_WORKERS        4
#define MCP_TEST_PATH_BYTES     256
#define MCP_TEST_DEEP_NESTING   20
#define MCP_TEST_DEEP_BYTES     1024
#define MCP_TEST_APP_START_MS   20
#define MCP_TEST_APP_ANSWER     42
#define MCP_TEST_NO_REVISION    "00000000"
#define MCP_TEST_APP_MANIFEST   "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"args\":{\"value\":42}}"

static cJSON *path_args(const char *path)
{
    cJSON *args = cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(args, "path", path));
    return args;
}

static bool call_is_tool_error(const char *token, const char *name, cJSON *args)
{
    cJSON *root = mcp_test_object_call(token, name, args);
    bool failed = mcp_test_is_tool_error(root);
    cJSON_Delete(root);
    return failed;
}

static bool call_is_rpc_error(const char *token, const char *name, const char *args)
{
    cJSON *root = mcp_test_response_json(mcp_test_call(token, name, args), MCP_TEST_HTTP_OK);
    bool failed = cJSON_GetObjectItem(root, "error") != NULL;
    cJSON_Delete(root);
    return failed;
}

static bool snapshot_has_array(const char *token, const char *name, const char *field)
{
    cJSON *root = mcp_test_response_json(mcp_test_call(token, name, "{}"), MCP_TEST_HTTP_OK);
    bool found = cJSON_IsArray(cJSON_GetObjectItem(mcp_test_snapshot(root), field));
    cJSON_Delete(root);
    return found;
}

static char *upload_script(const char *token, const char *name, const char *source)
{
    cJSON *args = cJSON_CreateObject();
    cJSON_AddStringToObject(args, "name", name);
    cJSON_AddStringToObject(args, "content", source);
    cJSON *root = mcp_test_object_call(token, "lua.upload", args);
    cJSON *value = mcp_test_snapshot(root);
    bool published = cJSON_IsTrue(cJSON_GetObjectItem(value, "published"));
    char *path = strdup(cJSON_GetObjectItem(value, "path")->valuestring);
    cJSON_Delete(root);
    TEST_ASSERT_TRUE(published);
    TEST_ASSERT_NOT_NULL(path);
    return path;
}

static bool check_script(const char *token, const char *path)
{
    cJSON *root = mcp_test_object_call(token, "lua.check", path_args(path));
    bool valid = !mcp_test_is_tool_error(root) && cJSON_IsTrue(cJSON_GetObjectItem(mcp_test_snapshot(root), "valid"));
    cJSON_Delete(root);
    return valid;
}

static void await_running(void)
{
    for (unsigned i = 0; i < MCP_TEST_POLL_LIMIT; ++i) {
        char *json = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_list(mcp_test_runtime(), mcp_test_host(), &json));
        bool running = strstr(json, "\"status\":\"running\"") != NULL;
        free(json);
        if (running) {
            return;
        }
        mcp_test_sleep_ms(1);
    }
    TEST_FAIL_MESSAGE("job did not start");
}

TEST_CASE("mcp server development tools are bounded and session scoped", "[mcp_server]")
{
    char first[MCP_SERVER_FAKE_SESSION_BYTES], second[MCP_SERVER_FAKE_SESSION_BYTES];
    mcp_test_open_sessions(first, second);
    cJSON *root = mcp_test_response_json(mcp_test_call(first, "device.describe", "{}"), MCP_TEST_HTTP_OK);
    bool guide = cJSON_GetObjectItem(mcp_test_snapshot(root), "guide") != NULL;
    cJSON_Delete(root);
    TEST_ASSERT_TRUE(guide);
    TEST_ASSERT_TRUE(snapshot_has_array(first, "lua.modules", "modules"));

    // Every upload publishes a new path, even under the same name.
    char *path = upload_script(first, "worker.lua", "print('BEGIN'); while true do end");
    char *other = upload_script(first, "worker.lua", "return {ok=true}");
    TEST_ASSERT_NOT_EQUAL(0, strcmp(path, other));
    free(other);
    TEST_ASSERT_TRUE(check_script(first, path));

    char *jobs[MCP_TEST_WORKERS];
    for (unsigned i = 0; i < MCP_TEST_WORKERS; ++i) {
        cJSON *args = path_args(path);
        cJSON_AddNumberToObject(args, "timeout_ms", 0);
        root = mcp_test_object_call(first, "lua.start", args);
        jobs[i] = strdup(cJSON_GetObjectItem(mcp_test_snapshot(root), "job_id")->valuestring);
        cJSON_Delete(root);
        TEST_ASSERT_NOT_NULL(jobs[i]);
    }
    await_running();
    TEST_ASSERT_TRUE(snapshot_has_array(first, "lua.jobs", "jobs"));
    // Inspection has an independent bounded VM and cannot be starved by worker saturation.
    TEST_ASSERT_TRUE(snapshot_has_array(first, "lua.modules", "modules"));
    TEST_ASSERT_TRUE(call_is_tool_error(first, "lua.start", path_args(path)));
    root = mcp_test_id_call(second, "lua.cancel", jobs[0]);
    bool foreign_cancel = mcp_test_is_tool_error(root);
    cJSON_Delete(root);
    root = mcp_test_id_call(second, "lua.logs", jobs[0]);
    bool foreign_logs = mcp_test_is_tool_error(root);
    cJSON_Delete(root);
    TEST_ASSERT_TRUE(foreign_cancel);
    TEST_ASSERT_TRUE(foreign_logs);
    TEST_ASSERT_TRUE(call_is_tool_error(second, "lua.start", path_args(path)));

    for (unsigned i = 0; i < MCP_TEST_WORKERS; ++i) {
        cJSON_Delete(mcp_test_id_call(first, "lua.cancel", jobs[i]));
        claw_lua_job_snapshot_t done = {0};
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(mcp_test_runtime(), CLAW_LUA_JOB_BY_ID, jobs[i], mcp_test_host(), MCP_TEST_JOB_TIMEOUT_MS,
                                                        &done));
        claw_lua_job_status_t status = done.status;
        claw_lua_runtime_snapshot_free(&done);
        TEST_ASSERT_EQUAL(CLAW_LUA_JOB_STOPPED, status);
        root = mcp_test_id_call(first, "lua.logs", jobs[i]);
        bool has_seq = cJSON_GetObjectItem(mcp_test_snapshot(root), "log_next_seq") != NULL;
        cJSON_Delete(root);
        free(jobs[i]);
        jobs[i] = NULL;
        TEST_ASSERT_TRUE(has_seq);
    }
    root = mcp_test_object_call(first, "lua.remove", path_args(path));
    bool removed = cJSON_IsTrue(cJSON_GetObjectItem(mcp_test_snapshot(root), "removed"));
    cJSON_Delete(root);
    free(path);
    TEST_ASSERT_TRUE(removed);

    path = upload_script(first, "broken.lua", "this is not Lua");
    bool broken_valid = check_script(first, path);
    free(path);
    TEST_ASSERT_FALSE(broken_valid);
    root = mcp_test_response_json(mcp_test_call(first, "lua.upload", "{\"name\":\"../evil.lua\",\"content\":\"return 1\"}"),
                                  MCP_TEST_HTTP_OK);
    bool escaped = !mcp_test_is_tool_error(root);
    cJSON_Delete(root);
    TEST_ASSERT_FALSE(escaped);
    TEST_ASSERT_TRUE(call_is_rpc_error(first, "lua.logs", "{\"job_id\":\"x\",\"max_bytes\":1.5}"));
    TEST_ASSERT_TRUE(call_is_rpc_error(first, "lua.jobs", "{\"unexpected\":true}"));
    TEST_ASSERT_TRUE(call_is_rpc_error(first, "lua.modules", "{\"a\":1,\"a\":2}"));
}

static cJSON *app_args(void)
{
    cJSON *args = cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(args, "app_id", "mcp_demo"));
    return args;
}

static void app_simple(const char *token, const char *name, bool error)
{
    cJSON_Delete(mcp_test_tool(token, name, app_args(), error));
}

static void app_upload(const char *token, const char *path, const char *content, bool error)
{
    cJSON *args = app_args();
    cJSON_AddStringToObject(args, "path", path);
    cJSON_AddStringToObject(args, "content", content);
    cJSON_Delete(mcp_test_tool(token, "app.upload", args, error));
}

static void app_upload_base64(const char *token, const char *content, int offset, bool final, bool error)
{
    cJSON *args = app_args();
    cJSON_AddStringToObject(args, "path", "assets/data.bin");
    cJSON_AddStringToObject(args, "encoding", "base64");
    cJSON_AddStringToObject(args, "content", content);
    if (offset >= 0) {
        cJSON_AddNumberToObject(args, "offset", offset);
    }
    if (!final) {
        cJSON_AddBoolToObject(args, "final", false);
    }
    cJSON_Delete(mcp_test_tool(token, "app.upload", args, error));
}

// A rejected manifest is staged but never validates.
static void app_reject_manifest(const char *token, const char *manifest)
{
    app_upload(token, "launcher.json", manifest, false);
    app_simple(token, "app.validate", true);
}

static char *app_validate(const char *token)
{
    cJSON *value = mcp_test_tool(token, "app.validate", app_args(), false);
    bool valid = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(value, "valid"));
    char *revision = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "revision")));
    cJSON_Delete(value);
    TEST_ASSERT_TRUE(valid);
    TEST_ASSERT_NOT_NULL(revision);
    return revision;
}

static void app_with_revision(const char *token, const char *name, const char *revision, const char *expected, bool error)
{
    cJSON *args = app_args();
    if (revision) {
        cJSON_AddStringToObject(args, "revision", revision);
    }
    if (expected) {
        cJSON_AddStringToObject(args, "expected_revision", expected);
    }
    cJSON_Delete(mcp_test_tool(token, name, args, error));
}

static cJSON *app_job(const char *token, const char *name, const char *id, bool error)
{
    cJSON *args = cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(args, "job_id", id));
    return mcp_test_tool(token, name, args, error);
}

static char *app_start(const char *token)
{
    cJSON *value = mcp_test_tool(token, "app.start", app_args(), false);
    char *id = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "job_id")));
    cJSON_Delete(value);
    TEST_ASSERT_NOT_NULL(id);
    return id;
}

static void app_wait_terminal(const char *token, const char *id)
{
    for (unsigned i = 0; i < MCP_TEST_POLL_LIMIT; ++i) {
        cJSON *value = app_job(token, "app.status", id, false);
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "status"));
        bool done = status && (!strcmp(status, "done") || !strcmp(status, "stopped"));
        cJSON_Delete(value);
        if (done) {
            return;
        }
        mcp_test_sleep_ms(1);
    }
    TEST_FAIL_MESSAGE("App did not stop");
}

static void assert_installed_asset(void)
{
    char path[MCP_TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/apps/mcp_demo/assets/data.bin", mcp_test_data_root()) < (int)sizeof(path));
    FILE *file = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(file);
    unsigned char bytes[4] = {0};
    size_t read = fread(bytes, 1, sizeof(bytes), file);
    fclose(file);
    TEST_ASSERT_EQUAL(sizeof(bytes), read);
    TEST_ASSERT_EQUAL_MEMORY("\0\xff\x80\x7f", bytes, sizeof(bytes));
}

static void stage_project(const char *token)
{
    app_simple(token, "app.begin", false);
    app_simple(token, "app.validate", true);
    app_reject_manifest(token, MCP_TEST_APP_MANIFEST);
    app_upload(token, "scripts/main.lua", "assert(require('helper')==7); print('app ready'); while true do end", false);
    app_upload(token, "scripts/helper.lua", "not valid Lua!", false);
    app_simple(token, "app.validate", true);
    app_upload(token, "scripts/helper.lua", "return 7", false);
    const char *bad_paths[] = {"../escape.lua", "/absolute", "a//b", "a/./b", "a/b.", "x.part", "x.old", "Scripts/other.lua"};
    for (unsigned i = 0; i < sizeof(bad_paths) / sizeof(bad_paths[0]); ++i) {
        app_upload(token, bad_paths[i], "return 1", true);
    }
    // Binary assets arrive in base64 chunks; an unfinished file blocks validation.
    app_upload_base64(token, "Zh==", -1, true, true);
    app_upload_base64(token, "AP+A", -1, false, false);
    app_simple(token, "app.validate", true);
    app_upload_base64(token, "fw==", 3, true, false);
    app_reject_manifest(token, "{\"schema_version\":1,\"id\":\"mcp_demo\",\"id\":\"other\",\"entry\":\"scripts/main.lua\"}");
    app_reject_manifest(token, "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts//main.lua\"}");
    app_reject_manifest(token, "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"icon\":\"assets/missing.jpg\"}");
    char deep[MCP_TEST_DEEP_BYTES] = "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"args\":{\"x\":";
    for (unsigned i = 0; i < MCP_TEST_DEEP_NESTING; ++i) {
        strcat(deep, "[");
    }
    strcat(deep, "0");
    for (unsigned i = 0; i < MCP_TEST_DEEP_NESTING; ++i) {
        strcat(deep, "]");
    }
    strcat(deep, "}}");
    app_reject_manifest(token, deep);
    app_upload(token, "launcher.json", MCP_TEST_APP_MANIFEST, false);
    app_reject_manifest(token, "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\","
                        "\"display_name\":\"1234567890123456789012345678901234567890\"}");
    app_upload(token, "launcher.json", MCP_TEST_APP_MANIFEST, false);
}

TEST_CASE("mcp server stages, installs and rolls back app projects", "[mcp_server]")
{
    char first[MCP_SERVER_FAKE_SESSION_BYTES], second[MCP_SERVER_FAKE_SESSION_BYTES];
    mcp_test_open_sessions(first, second);
    stage_project(first);
    char *revision = app_validate(first);
    app_with_revision(first, "app.install", MCP_TEST_NO_REVISION, NULL, true);
    app_with_revision(first, "app.install", revision, NULL, false);
    app_simple(first, "app.files", true);
    app_simple(second, "app.files", true);
    assert_installed_asset();

    char *id = app_start(first);
    mcp_test_sleep_ms(MCP_TEST_APP_START_MS);
    cJSON_Delete(app_job(second, "app.stop", id, true));
    app_simple(first, "app.begin", false);
    app_upload(first, "launcher.json", MCP_TEST_APP_MANIFEST, false);
    app_upload(first, "scripts/main.lua", "return {answer=args.value}", false);
    char *updated = app_validate(first);
    // A running App keeps its package: neither install nor remove may replace it.
    app_with_revision(first, "app.install", updated, revision, true);
    app_with_revision(first, "app.remove", NULL, revision, true);
    cJSON_Delete(app_job(first, "app.stop", id, false));
    app_wait_terminal(first, id);
    free(id);

    app_with_revision(first, "app.install", updated, MCP_TEST_NO_REVISION, true);
    char target[MCP_TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(target, sizeof(target), "%s/apps/mcp_demo", mcp_test_data_root()) < (int)sizeof(target));
    // A failed publish rename must restore the installed package.
    mcp_server_fake_fail_rename(target);
    app_with_revision(first, "app.install", updated, revision, true);
    TEST_ASSERT_FALSE(mcp_server_fake_rename_pending());
    cJSON *value = mcp_test_tool(first, "app.list", app_args(), false);
    TEST_ASSERT_EQUAL_STRING(revision, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "revision")));
    cJSON_Delete(value);

    app_with_revision(first, "app.install", updated, revision, false);
    id = app_start(first);
    app_wait_terminal(first, id);
    value = app_job(first, "app.status", id, false);
    free(id);
    double answer = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(value, "value"),
                                                                          "answer"));
    cJSON_Delete(value);
    TEST_ASSERT_EQUAL(MCP_TEST_APP_ANSWER, (int)answer);
    app_with_revision(first, "app.remove", NULL, revision, true);
    app_with_revision(first, "app.remove", NULL, updated, false);
    app_simple(first, "app.list", true);
    app_simple(first, "app.begin", false);
    app_simple(first, "app.discard", false);
    free(revision);
    free(updated);
}
