/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "host_server.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

#define MCP_APPS_DELAY_MS(ms) vTaskDelay(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : 1)

static unsigned s_sequence = 10000;
static char *s_fail_target;

int __real_rename(const char *source, const char *target);

int __wrap_rename(const char *source, const char *target)
{
    if (s_fail_target && !strcmp(target, s_fail_target) && strstr(source, "/mcp/")) {
        free(s_fail_target);
        s_fail_target = NULL;
        errno = EIO;
        return -1;
    }
    return __real_rename(source, target);
}

void host_apps_reset(void)
{
    s_sequence = 10000;
    free(s_fail_target);
    s_fail_target = NULL;
}

static cJSON *call_tool(const char *session, const char *name, cJSON *args, bool error)
{
    cJSON *body = cJSON_CreateObject();
    cJSON *params = cJSON_CreateObject();
    TEST_ASSERT_TRUE(body && params);
    cJSON_AddStringToObject(body, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(body, "id", ++s_sequence);
    cJSON_AddStringToObject(body, "method", "tools/call");
    cJSON_AddItemToObject(body, "params", params);
    cJSON_AddStringToObject(params, "name", name);
    cJSON_AddItemToObject(params, "arguments", args);
    char *text = cJSON_PrintUnformatted(body);
    TEST_ASSERT_NOT_NULL(text);
    host_response_t response = host_server_request(HTTP_POST, text, session, "2025-11-25", NULL);
    free(text);
    cJSON_Delete(body);
    TEST_ASSERT_EQUAL(200, response.status);
    cJSON *root = cJSON_Parse(response.body);
    free(response.body);
    TEST_ASSERT_NOT_NULL(root);
    cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");
    if (!result) {
        text = cJSON_PrintUnformatted(root);
        fprintf(stderr, "Missing App result: %s\n", text);
        free(text);
    }
    TEST_ASSERT_NOT_NULL(result);
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "isError")) != error) {
        text = cJSON_PrintUnformatted(root);
        fprintf(stderr, "%s unexpected error state: %s\n", name, text);
        free(text);
        TEST_FAIL_MESSAGE("unexpected app tool error state");
    }
    cJSON *value = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(result, "structuredContent"), true);
    cJSON_Delete(root);
    TEST_ASSERT_NOT_NULL(value);
    return value;
}

static cJSON *make_args(void)
{
    cJSON *a = cJSON_CreateObject();
    TEST_ASSERT_NOT_NULL(a);
    cJSON_AddStringToObject(a, "app_id", "mcp_demo");
    return a;
}

static void run_simple(const char *session, const char *name, bool error)
{
    cJSON_Delete(call_tool(session, name, make_args(), error));
}

static cJSON *run_upload(const char *session, const char *path, const char *content, bool error)
{
    cJSON *a = make_args();
    cJSON_AddStringToObject(a, "path", path);
    cJSON_AddStringToObject(a, "content", content);
    return call_tool(session, "app.upload", a, error);
}

static cJSON *run_job(const char *session, const char *name, const char *id, bool error)
{
    cJSON *a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "job_id", id);
    return call_tool(session, name, a, error);
}

static void wait_terminal(const char *session, const char *id)
{
    for (unsigned i = 0; i < 3000; ++i) {
        cJSON *value = run_job(session, "app.status", id, false);
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "status"));
        bool done = !strcmp(status, "done") || !strcmp(status, "stopped");
        cJSON_Delete(value);
        if (done) {
            return;
        }
        MCP_APPS_DELAY_MS(1);
    }
    TEST_FAIL_MESSAGE("App did not stop");
}

static char *run_validate(const char *session)
{
    cJSON *value = call_tool(session, "app.validate", make_args(), false);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(value, "valid")));
    char *revision = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "revision")));
    cJSON_Delete(value);
    TEST_ASSERT_NOT_NULL(revision);
    return revision;
}

static void run_install(const char *session, const char *revision, const char *expected, bool error)
{
    cJSON *a = make_args();
    cJSON_AddStringToObject(a, "revision", revision);
    if (expected) {
        cJSON_AddStringToObject(a, "expected_revision", expected);
    }
    cJSON_Delete(call_tool(session, "app.install", a, error));
}

void host_app_tests(const char *session, const char *stranger, const char *data_root)
{
    const char *manifest =
        "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"args\":{\"value\":42}}";
    run_simple(session, "app.begin", false);
    run_simple(session, "app.validate", true);
    cJSON_Delete(run_upload(session, "launcher.json", manifest, false));
    run_simple(session, "app.validate", true);
    cJSON_Delete(run_upload(session, "scripts/main.lua",
                            "assert(require('helper')==7); print('app ready'); while true do end", false));
    cJSON_Delete(run_upload(session, "scripts/helper.lua", "not valid Lua!", false));
    run_simple(session, "app.validate", true);
    cJSON_Delete(run_upload(session, "scripts/helper.lua", "return 7", false));
    const char *bad_paths[] = {
        "../escape.lua", "/absolute", "a//b", "a/./b", "a/b.", "x.part", "x.old", "Scripts/other.lua"
    };
    for (unsigned i = 0; i < sizeof(bad_paths) / sizeof(*bad_paths); ++i) {
        cJSON_Delete(run_upload(session, bad_paths[i], "return 1", true));
    }

    cJSON *a = make_args();
    cJSON_AddStringToObject(a, "path", "assets/data.bin");
    cJSON_AddStringToObject(a, "encoding", "base64");
    cJSON_AddStringToObject(a, "content", "Zh==");
    cJSON_Delete(call_tool(session, "app.upload", a, true));

    a = make_args();
    cJSON_AddStringToObject(a, "path", "assets/data.bin");
    cJSON_AddStringToObject(a, "encoding", "base64");
    cJSON_AddStringToObject(a, "content", "AP+A");
    cJSON_AddBoolToObject(a, "final", false);
    cJSON_Delete(call_tool(session, "app.upload", a, false));
    run_simple(session, "app.validate", true);

    a = make_args();
    cJSON_AddStringToObject(a, "path", "assets/data.bin");
    cJSON_AddStringToObject(a, "encoding", "base64");
    cJSON_AddStringToObject(a, "content", "fw==");
    cJSON_AddNumberToObject(a, "offset", 3);
    cJSON_Delete(call_tool(session, "app.upload", a, false));

    cJSON_Delete(run_upload(session, "launcher.json",
                            "{\"schema_version\":1,\"id\":\"mcp_demo\",\"id\":\"other\",\"entry\":\"scripts/main.lua\"}",
                            false));
    run_simple(session, "app.validate", true);
    cJSON_Delete(run_upload(session, "launcher.json",
                            "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts//main.lua\"}", false));
    run_simple(session, "app.validate", true);
    cJSON_Delete(run_upload(session, "launcher.json",
                            "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\","
                            "\"icon\":\"assets/missing.jpg\"}", false));
    run_simple(session, "app.validate", true);

    char *deep = calloc(1, 1024);
    TEST_ASSERT_NOT_NULL(deep);
    strcpy(deep, "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"args\":{\"x\":");
    for (unsigned i = 0; i < 20; ++i) {
        strcat(deep, "[");
    }
    strcat(deep, "0");
    for (unsigned i = 0; i < 20; ++i) {
        strcat(deep, "]");
    }
    strcat(deep, "}}");
    cJSON_Delete(run_upload(session, "launcher.json", deep, false));
    free(deep);
    run_simple(session, "app.validate", true);

    cJSON_Delete(run_upload(session, "launcher.json", manifest, false));
    cJSON_Delete(run_upload(session, "launcher.json",
                            "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\","
                            "\"display_name\":\"1234567890123456789012345678901234567890\"}", false));
    run_simple(session, "app.validate", true);
    cJSON_Delete(run_upload(session, "launcher.json", manifest, false));

    char *revision = run_validate(session);
    run_install(session, "00000000", NULL, true);
    run_install(session, revision, NULL, false);
    run_simple(session, "app.files", true);
    run_simple(stranger, "app.files", true);

    char *binary = NULL;
    TEST_ASSERT_TRUE(asprintf(&binary, "%s/apps/mcp_demo/assets/data.bin", data_root) > 0);
    FILE *f = fopen(binary, "rb");
    TEST_ASSERT_NOT_NULL(f);
    unsigned char bytes[4];
    TEST_ASSERT_EQUAL(4, fread(bytes, 1, 4, f));
    TEST_ASSERT_EQUAL_MEMORY("\0\xff\x80\x7f", bytes, 4);
    fclose(f);
    free(binary);

    cJSON *value = call_tool(session, "app.start", make_args(), false);
    char *id = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "job_id")));
    cJSON_Delete(value);
    TEST_ASSERT_NOT_NULL(id);
    MCP_APPS_DELAY_MS(20);
    cJSON_Delete(run_job(stranger, "app.stop", id, true));

    run_simple(session, "app.begin", false);
    cJSON_Delete(run_upload(session, "launcher.json", manifest, false));
    cJSON_Delete(run_upload(session, "scripts/main.lua", "return {answer=args.value}", false));
    char *updated = run_validate(session);
    run_install(session, updated, revision, true); /* Running App retains its package. */
    a = make_args();
    cJSON_AddStringToObject(a, "expected_revision", revision);
    cJSON_Delete(call_tool(session, "app.remove", a, true));

    cJSON_Delete(run_job(session, "app.stop", id, false));
    wait_terminal(session, id);
    free(id);

    run_install(session, updated, "00000000", true);
    TEST_ASSERT_TRUE(asprintf(&s_fail_target, "%s/apps/mcp_demo", data_root) > 0);
    run_install(session, updated, revision, true);
    TEST_ASSERT_NULL(s_fail_target); /* Failed rename must restore old package. */

    value = call_tool(session, "app.list", make_args(), false);
    TEST_ASSERT_EQUAL_STRING(revision, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "revision")));
    cJSON_Delete(value);

    run_install(session, updated, revision, false);
    value = call_tool(session, "app.start", make_args(), false);
    id = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "job_id")));
    cJSON_Delete(value);
    TEST_ASSERT_NOT_NULL(id);
    wait_terminal(session, id);

    value = run_job(session, "app.status", id, false);
    TEST_ASSERT_EQUAL(42, (int)cJSON_GetNumberValue(
                          cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(value, "value"), "answer")));
    cJSON_Delete(value);
    free(id);

    a = make_args();
    cJSON_AddStringToObject(a, "expected_revision", revision);
    cJSON_Delete(call_tool(session, "app.remove", a, true));
    a = make_args();
    cJSON_AddStringToObject(a, "expected_revision", updated);
    cJSON_Delete(call_tool(session, "app.remove", a, false));

    run_simple(session, "app.list", true);
    run_simple(session, "app.begin", false);
    run_simple(session, "app.discard", false);
    free(revision);
    free(updated);
}
