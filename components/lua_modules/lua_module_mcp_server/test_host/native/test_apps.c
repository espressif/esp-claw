/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cJSON.h"
#include "esp_http_server.h"
static unsigned sequence = 10000;
static char *fail_target;
int __real_rename(const char *source, const char *target);
int __wrap_rename(const char *source, const char *target)
{
    if (fail_target && !strcmp(target, fail_target) && strstr(source, "/mcp/")) {
        free(fail_target); fail_target = NULL; errno = EIO; return -1;
    }
    return __real_rename(source, target);
}

static cJSON *call(const char *session, const char *name, cJSON *args, bool error)
{
    cJSON *body = cJSON_CreateObject(), *params = cJSON_CreateObject();
    assert(body && params);
    cJSON_AddStringToObject(body, "jsonrpc", "2.0"); cJSON_AddNumberToObject(body, "id", ++sequence);
    cJSON_AddStringToObject(body, "method", "tools/call"); cJSON_AddItemToObject(body, "params", params);
    cJSON_AddStringToObject(params, "name", name); cJSON_AddItemToObject(params, "arguments", args);
    char *text = cJSON_PrintUnformatted(body); assert(text);
    host_response_t response = host_server_request(HTTP_POST, text, session, "2025-11-25", NULL);
    free(text); cJSON_Delete(body); assert(response.status == 200);
    cJSON *root = cJSON_Parse(response.body); free(response.body); assert(root);
    cJSON *result = cJSON_GetObjectItemCaseSensitive(root, "result");
    if (!result) {
        text = cJSON_PrintUnformatted(root);
        fprintf(stderr, "Missing App result: %s\n", text);
        free(text);
    }
    assert(result);
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(result, "isError")) != error) {
        text = cJSON_PrintUnformatted(root); fprintf(stderr, "%s unexpected error state: %s\n", name, text); free(text); assert(false);
    }
    cJSON *value = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(result, "structuredContent"), true);
    cJSON_Delete(root); assert(value); return value;
}

static cJSON *args(void)
{
    cJSON *a = cJSON_CreateObject();
    assert(a);
    cJSON_AddStringToObject(a, "app_id", "mcp_demo");
    return a;
}

static void simple(const char *session, const char *name, bool error)
{
    cJSON_Delete(call(session, name, args(), error));
}

static cJSON *upload(const char *session, const char *path, const char *content, bool error)
{
    cJSON *a = args(); cJSON_AddStringToObject(a, "path", path); cJSON_AddStringToObject(a, "content", content);
    return call(session, "app.upload", a, error);
}

static cJSON *job(const char *session, const char *name, const char *id, bool error)
{
    cJSON *a = cJSON_CreateObject(); cJSON_AddStringToObject(a, "job_id", id); return call(session, name, a, error);
}

static void wait_terminal(const char *session, const char *id)
{
    for (unsigned i = 0; i < 3000; ++i) {
        cJSON *value = job(session, "app.status", id, false);
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "status"));
        bool done = !strcmp(status, "done") || !strcmp(status, "stopped"); cJSON_Delete(value);
        if (done) {
            return;
        }
        usleep(1000);
    }
    assert(!"App did not stop");
}

static char *validate(const char *session)
{
    cJSON *value = call(session, "app.validate", args(), false);
    assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(value, "valid")));
    char *revision = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "revision")));
    cJSON_Delete(value); assert(revision); return revision;
}

static void install(const char *session, const char *revision, const char *expected, bool error)
{
    cJSON *a = args(); cJSON_AddStringToObject(a, "revision", revision);
    if (expected) {
        cJSON_AddStringToObject(a, "expected_revision", expected);
    }
    cJSON_Delete(call(session, "app.install", a, error));
}

void host_app_tests(const char *session, const char *stranger, const char *data_root)
{
    const char *manifest = "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"args\":{\"value\":42}}";
    simple(session, "app.begin", false);
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "launcher.json", manifest, false));
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "scripts/main.lua", "assert(require('helper')==7); print('app ready'); while true do end", false));
    cJSON_Delete(upload(session, "scripts/helper.lua", "not valid Lua!", false));
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "scripts/helper.lua", "return 7", false));
    const char *bad_paths[] = {"../escape.lua", "/absolute", "a//b", "a/./b", "a/b.", "x.part", "x.old", "Scripts/other.lua"};
    for (unsigned i = 0; i < sizeof(bad_paths) / sizeof(*bad_paths); ++i) {
        cJSON_Delete(upload(session, bad_paths[i], "return 1", true));
    }
    cJSON *a = args(); cJSON_AddStringToObject(a, "path", "assets/data.bin"); cJSON_AddStringToObject(a, "encoding", "base64");
    cJSON_AddStringToObject(a, "content", "Zh=="); cJSON_Delete(call(session, "app.upload", a, true));
    a = args(); cJSON_AddStringToObject(a, "path", "assets/data.bin"); cJSON_AddStringToObject(a, "encoding", "base64");
    cJSON_AddStringToObject(a, "content", "AP+A"); cJSON_AddBoolToObject(a, "final", false);
    cJSON_Delete(call(session, "app.upload", a, false));
    simple(session, "app.validate", true);
    a = args(); cJSON_AddStringToObject(a, "path", "assets/data.bin"); cJSON_AddStringToObject(a, "encoding", "base64");
    cJSON_AddStringToObject(a, "content", "fw=="); cJSON_AddNumberToObject(a, "offset", 3);
    cJSON_Delete(call(session, "app.upload", a, false));
    cJSON_Delete(upload(session, "launcher.json", "{\"schema_version\":1,\"id\":\"mcp_demo\",\"id\":\"other\",\"entry\":\"scripts/main.lua\"}", false));
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "launcher.json", "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts//main.lua\"}", false));
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "launcher.json", "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"icon\":\"assets/missing.jpg\"}", false));
    simple(session, "app.validate", true);
    char *deep = calloc(1, 1024); assert(deep);
    strcpy(deep, "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"args\":{\"x\":");
    for (unsigned i = 0; i < 20; ++i) {
        strcat(deep, "[");
    }
    strcat(deep, "0");
    for (unsigned i = 0; i < 20; ++i) {
        strcat(deep, "]");
    }
    strcat(deep, "}}");
    cJSON_Delete(upload(session, "launcher.json", deep, false)); free(deep);
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "launcher.json", manifest, false));
    cJSON_Delete(upload(session, "launcher.json", "{\"schema_version\":1,\"id\":\"mcp_demo\",\"entry\":\"scripts/main.lua\",\"display_name\":\"1234567890123456789012345678901234567890\"}", false));
    simple(session, "app.validate", true);
    cJSON_Delete(upload(session, "launcher.json", manifest, false));
    char *revision = validate(session);
    install(session, "00000000", NULL, true);
    install(session, revision, NULL, false);
    simple(session, "app.files", true);
    simple(stranger, "app.files", true);
    char *binary;
    assert(asprintf(&binary, "%s/apps/mcp_demo/assets/data.bin", data_root) > 0);
    FILE *f = fopen(binary, "rb"); assert(f); unsigned char bytes[4];
    assert(fread(bytes, 1, 4, f) == 4 && !memcmp(bytes, "\0\xff\x80\x7f", 4)); fclose(f); free(binary);
    cJSON *value = call(session, "app.start", args(), false);
    char *id = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "job_id"))); cJSON_Delete(value); assert(id);
    usleep(20000);
    cJSON_Delete(job(stranger, "app.stop", id, true));
    simple(session, "app.begin", false);
    cJSON_Delete(upload(session, "launcher.json", manifest, false));
    cJSON_Delete(upload(session, "scripts/main.lua", "return {answer=args.value}", false));
    char *updated = validate(session);
    install(session, updated, revision, true); // Running App retains its package.
    a = args(); cJSON_AddStringToObject(a, "expected_revision", revision); cJSON_Delete(call(session, "app.remove", a, true));
    cJSON_Delete(job(session, "app.stop", id, false)); wait_terminal(session, id); free(id);
    install(session, updated, "00000000", true);
    assert(asprintf(&fail_target, "%s/apps/mcp_demo", data_root) > 0);
    install(session, updated, revision, true); assert(!fail_target); // Failed rename must restore old package.
    value = call(session, "app.list", args(), false);
    assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "revision")), revision)); cJSON_Delete(value);
    install(session, updated, revision, false);
    value = call(session, "app.start", args(), false);
    id = strdup(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(value, "job_id"))); cJSON_Delete(value); assert(id);
    wait_terminal(session, id);
    value = job(session, "app.status", id, false);
    assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(value, "value"), "answer")) == 42);
    cJSON_Delete(value); free(id);
    a = args(); cJSON_AddStringToObject(a, "expected_revision", revision); cJSON_Delete(call(session, "app.remove", a, true));
    a = args(); cJSON_AddStringToObject(a, "expected_revision", updated); cJSON_Delete(call(session, "app.remove", a, false));
    simple(session, "app.list", true);
    simple(session, "app.begin", false); simple(session, "app.discard", false);
    free(revision); free(updated);
    puts("MCP App project, binary upload, validation, lifecycle, revision and rollback tests passed");
}
