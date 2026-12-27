/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Lua executes the production gateway/session bindings with scoped identities and cancellation.
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "claw_im_session_command.h"
#include "claw_paths.h"
#include "im_test.h"
#include "lua_module_im.h"
#include "unity.h"

#define LUA_FIRST_ID        UINT32_C(3000000000)
#define LUA_LISTED_IDS      512
#define LUA_TIMEOUT_MS      5000
#define LUA_CANCEL_MS       3000
#define LUA_SHORT_MS        50
#define LUA_SEND_BUDGET_MS  5000
#define LUA_MAX_RESULT      65536
#define LUA_OOM_ROUNDS      8
#define LUA_GATEWAY_STOP_MS 1000
#define LUA_SESSION_ID      42

typedef struct {
    char data[IM_TEST_PATH_BYTES];
    char system[IM_TEST_PATH_BYTES];
    char results[IM_TEST_PATH_BYTES];
    claw_lua_runtime_handle_t runtime;
    claw_im_gateway_handle_t gateway;
    claw_im_session_handle_t sessions;
    claw_execution_context_t context;
    atomic_uint opens, creates, sends, media_sends;
    atomic_bool block, entered;
    atomic_size_t text_length;
} lua_fixture_t;

static lua_fixture_t s_lua;

static esp_err_t agent_create(agent_host_handle_t host, claw_agent_session_persistence_t persistence, uint32_t *out)
{
    (void)host;
    (void)persistence;
    *out = LUA_FIRST_ID + atomic_fetch_add(&s_lua.creates, 1);
    return ESP_OK;
}

static esp_err_t agent_open(agent_host_handle_t host, const claw_execution_context_t *ctx, uint32_t id)
{
    (void)host;
    (void)ctx;
    atomic_fetch_add(&s_lua.opens, 1);
    return id < LUA_FIRST_ID ? ESP_ERR_NOT_FOUND : ESP_OK;
}

static esp_err_t agent_remove(agent_host_handle_t host, uint32_t id)
{
    (void)host;
    (void)id;
    return ESP_OK;
}

static esp_err_t agent_list(agent_host_handle_t host, uint32_t *ids, size_t capacity, size_t *count)
{
    (void)host;
    *count = LUA_LISTED_IDS;
    if (ids) {
        assert(capacity >= LUA_LISTED_IDS);
        for (unsigned i = 0; i < LUA_LISTED_IDS; ++i) {
            ids[i] = LUA_FIRST_ID + i;
        }
    }
    return ESP_OK;
}

static const im_test_agent_ops_t s_agent_ops = {
    .create = agent_create, .open = agent_open, .remove = agent_remove, .list = agent_list
};

static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    return ESP_OK;
}

// Backend callbacks run on Lua workers; assert() instead of Unity.
static esp_err_t send(const claw_im_gateway_message_t *message, void *ctx)
{
    (void)ctx;
    assert(!strcmp(message->channel, "web") && !strcmp(message->chat_id, "host-chat"));
    assert(message->control && message->control->deadline_us > 0);
    assert(claw_im_gateway_remaining_ms(message->control, 120000) <= LUA_SEND_BUDGET_MS);
    atomic_fetch_add(&s_lua.sends, 1);
    atomic_store(&s_lua.text_length, strlen(message->message));
    atomic_store(&s_lua.entered, true);
    while (atomic_load(&s_lua.block)) {
        esp_err_t err = claw_im_gateway_check_control(message->control);
        if (err != ESP_OK) {
            return err;
        }
        im_test_sleep_ms(1);
    }
    return !strcmp(message->message, "fail") ? ESP_FAIL : ESP_OK;
}

static esp_err_t media(const claw_im_gateway_media_t *request, void *ctx)
{
    (void)ctx;
    assert(request->control && claw_im_gateway_check_control(request->control) == ESP_OK);
    assert(!strcmp(request->channel, "web") && !strcmp(request->chat_id, "host-chat"));
    assert(!strncmp(request->path, s_lua.data, strlen(s_lua.data)));
    atomic_fetch_add(&s_lua.media_sends, 1);
    return ESP_OK;
}

static void make_dir(const char *path)
{
    TEST_ASSERT_TRUE(mkdir(path, 0755) == 0 || errno == EEXIST);
}

static void begin(void)
{
    memset(&s_lua, 0, sizeof(s_lua));
    s_lua.context = (claw_execution_context_t) {
        .source = CLAW_EXECUTION_MODEL, .principal = "model", .session_id = LUA_SESSION_ID, .channel = "web", .chat_id = "host-chat"
    };
    im_test_set_agent(&s_agent_ops);
    im_test_join_path(s_lua.data, "data");
    im_test_join_path(s_lua.system, "system");
    TEST_ASSERT(snprintf(s_lua.results, sizeof(s_lua.results), "%s/results", s_lua.data) < (int)sizeof(s_lua.results));
    make_dir(s_lua.data);
    make_dir(s_lua.system);
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_DATA, s_lua.data));
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set(CLAW_PATH_SYSTEM, s_lua.system));
    const claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 2, .max_vm_bytes = 256 * 1024, .max_script_bytes = LUA_MAX_RESULT,
        .max_args_bytes = LUA_MAX_RESULT, .log_bytes = 256, .result_ttl_seconds = 600, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .max_result_bytes = LUA_MAX_RESULT, .max_inline_result_bytes = LUA_MAX_RESULT,
        .result_storage_bytes = 128 * 1024, .default_timeout_ms = LUA_TIMEOUT_MS, .system_root = s_lua.system,
        .data_root = s_lua.data, .results_dir = s_lua.results
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_lua.runtime));
    const claw_im_gateway_config_t gateway = CLAW_IM_GATEWAY_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_create(&gateway, &s_lua.gateway));
    const claw_im_gateway_platform_ops_t ops = {.send_message = send, .send_file = media};
    const claw_im_gateway_platform_config_t platform = {.channel = "web", .ops = &ops};
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_register_platform(s_lua.gateway, &platform));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_set_platform_enabled(s_lua.gateway, "web", true));
    const claw_im_session_config_t sessions = {.agent = (void *)1, .bindings_namespace = "im-test", .publish = publish};
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_create(&sessions, &s_lua.sessions));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_select(s_lua.sessions, "web", "host-chat", UINT32_MAX));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_im_register(s_lua.runtime, s_lua.gateway, s_lua.sessions));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_lua.runtime));
}

static void end(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(s_lua.runtime, LUA_TIMEOUT_MS));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(s_lua.runtime));
    s_lua.runtime = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_stop(s_lua.gateway, LUA_GATEWAY_STOP_MS));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_unregister_platform(s_lua.gateway, "web"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_gateway_delete(s_lua.gateway));
    s_lua.gateway = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_im_session_delete(s_lua.sessions));
    s_lua.sessions = NULL;
}

static char *run(const char *code, claw_lua_job_status_t status, size_t inline_bytes)
{
    claw_lua_request_t request = {.code = code, .max_inline_result_bytes = inline_bytes};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_lua.runtime, &request, &s_lua.context, id));
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_lua.runtime, CLAW_LUA_JOB_BY_ID, id, &s_lua.context, LUA_TIMEOUT_MS, &result));
    TEST_ASSERT_EQUAL_MESSAGE(status, result.status, result.json);
    char *json = result.json;
    result.json = NULL;
    claw_lua_runtime_snapshot_free(&result);
    return json;
}

static void check(const char *code, claw_lua_job_status_t status, const char *fragment)
{
    char *json = run(code, status, LUA_MAX_RESULT);
    bool found = strstr(json, fragment);
    if (!found) {
        printf("Missing %s in %s\n", fragment, json);
    }
    free(json);
    TEST_ASSERT_TRUE(found);
}

static void check_path(const char *format, const char *path, claw_lua_job_status_t status, const char *fragment)
{
    char code[2 * IM_TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(code, sizeof(code), format, path) < (int)sizeof(code));
    check(code, status, fragment);
}

static void cancellation(bool cancel)
{
    atomic_store(&s_lua.entered, false);
    atomic_store(&s_lua.block, true);
    claw_lua_request_t request = {.code = "return require('im').send_message{message='wait'}",
                                  .timeout_ms = cancel ? LUA_CANCEL_MS : LUA_SHORT_MS, .timeout_set = true
                                 };
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_lua.runtime, &request, &s_lua.context, id));
    while (!atomic_load(&s_lua.entered)) {
        im_test_sleep_ms(1);
    }
    if (cancel) {
        check("return require('im').send_message{message='busy'}", CLAW_LUA_JOB_FAILED, "invalid_state");
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_lua.runtime, CLAW_LUA_JOB_BY_ID, id, &s_lua.context, NULL));
    }
    claw_lua_job_snapshot_t result = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_lua.runtime, CLAW_LUA_JOB_BY_ID, id, &s_lua.context, LUA_CANCEL_MS, &result));
    claw_lua_job_status_t status = result.status;
    claw_lua_runtime_snapshot_free(&result);
    atomic_store(&s_lua.block, false);
    TEST_ASSERT_EQUAL(cancel ? CLAW_LUA_JOB_STOPPED : CLAW_LUA_JOB_TIMEOUT, status);
    check("return require('im').send_message{message='after-stop'}", CLAW_LUA_JOB_DONE, "accepted");
}

TEST_CASE("im Lua sends stay within the caller's route and validate every argument", "[im][lua]")
{
    begin();
    check("return require('im').session.get()", CLAW_LUA_JOB_DONE, "4294967295");
    check("return require('im').send_message{message=string.rep('x',40000)}", CLAW_LUA_JOB_DONE, "accepted");
    TEST_ASSERT_EQUAL(40000, atomic_load(&s_lua.text_length));
    unsigned count = atomic_load(&s_lua.sends);
    check("return require('im').send_message{message='escape',chat_id='other'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check("return require('im').send_message{message='escape',channel='telegram'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check("return require('im').send_message{message='bad',extra=1}", CLAW_LUA_JOB_FAILED, "unknown IM option");
    check("return require('im').send_message{message='a\\0b'}", CLAW_LUA_JOB_FAILED, "contains NUL");
    check("return require('im').send_message{message=string.char(255)}", CLAW_LUA_JOB_FAILED, "UTF-8");
    check("return require('im').send_message{message=string.rep('x',65537)}", CLAW_LUA_JOB_FAILED, "too long");
    TEST_ASSERT_EQUAL(count, atomic_load(&s_lua.sends));
    check("return require('im').send_message{message='fail'}", CLAW_LUA_JOB_FAILED, "im_failed");
    check("return require('im').session.select{session_id='3000000001'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check("return require('im').session.command{message='/session new'}", CLAW_LUA_JOB_FAILED, "forbidden");
    TEST_ASSERT_EQUAL(0, atomic_load(&s_lua.creates));
    s_lua.context.source = CLAW_EXECUTION_MCP;
    check("return require('im').send_message{message='escape',chat_id='other'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check("return require('im').session.command{message='/session list'}", CLAW_LUA_JOB_FAILED, "forbidden");
    s_lua.context.source = CLAW_EXECUTION_MODEL;
    s_lua.context.channel = NULL;
    check("return require('im').send_message{channel='web',message='escape'}", CLAW_LUA_JOB_FAILED, "forbidden");
    s_lua.context.channel = "web";
    check("return require('im').send_file{path='/etc/passwd'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check_path("return require('im').send_file{path='%s/test.txt'}", s_lua.data, CLAW_LUA_JOB_DONE, "accepted");
    TEST_ASSERT_EQUAL(1, atomic_load(&s_lua.media_sends));
    check_path("return require('im').send_image{path='%s/test.png'}", s_lua.data, CLAW_LUA_JOB_FAILED, "unsupported");
    // A spilled result belongs to the producing session only.
    char *json = run("return string.rep('r',12000)", CLAW_LUA_JOB_DONE, 128);
    cJSON *root = cJSON_Parse(json);
    free(json);
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result_ref"), "path"));
    TEST_ASSERT_NOT_NULL(path);
    check_path("return require('im').send_file{path='%s'}", path, CLAW_LUA_JOB_DONE, "accepted");
    ++s_lua.context.session_id;
    check_path("return require('im').send_file{path='%s'}", path, CLAW_LUA_JOB_FAILED, "forbidden");
    --s_lua.context.session_id;
    cJSON_Delete(root);
    end();
}

TEST_CASE("im Lua sends stop promptly on cancel and on job timeout", "[im][lua]")
{
    begin();
    cancellation(true);
    cancellation(false);
    end();
}

TEST_CASE("im Lua router commands select sessions and survive VM allocation failures", "[im][lua]")
{
    begin();
    s_lua.context.source = CLAW_EXECUTION_ROUTER;
    check("return require('im').session.select{session_id='3000000001'}", CLAW_LUA_JOB_DONE, "3000000001");
    check("return require('im').session.select{session_id=4}", CLAW_LUA_JOB_FAILED, "not_found");
    check("return require('im').session.get()", CLAW_LUA_JOB_DONE, "3000000001");
    check("return require('im').session.command{message='/session new'}", CLAW_LUA_JOB_DONE, "Started a new");
    TEST_ASSERT_EQUAL(1, atomic_load(&s_lua.creates));
    check("local s=assert(require('im').session.command{message='/session list'}); "
          "assert(#s>4096 and s:find('3000000511')); return true", CLAW_LUA_JOB_DONE, "true");
    // Repeated VM allocation failures do not leak borrowed service ownership or budgeted command output.
    for (unsigned i = 0; i < LUA_OOM_ROUNDS; ++i) {
        check("local s=assert(require('im').session.command{message='/session list'}); "
              "return s..string.rep('x',1000000)", CLAW_LUA_JOB_FAILED, "memory");
    }
    check("return require('im').session.get()", CLAW_LUA_JOB_DONE, "3000000000");
    end();
}
