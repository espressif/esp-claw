/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Lua executes the production gateway/session bindings with scoped identities and cancellation.
#include "lua_module_im.h"
#include "claw_im_session_command.h"
#include "claw_paths.h"
#include "cJSON.h"
#include "nvs.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *roots[CLAW_PATH_ROOT_MAX];
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

size_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src), copy = n < size ? n : size - 1;
    if (size) {
        memcpy(dst, src, copy);
        dst[copy] = 0;
    }
    return n;
}

static void *blob;
static size_t blob_size;
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *out)
{
    (void)name;
    (void)mode;
    *out = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *size)
{
    (void)h; (void)key;
    if (!blob) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out) {
        assert(*size >= blob_size);
        memcpy(out, blob, blob_size);
    }
    *size = blob_size; return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t size)
{
    (void)h; (void)key;
    free(blob); blob = malloc(size); assert(blob);
    memcpy(blob, data, size); blob_size = size; return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    return ESP_OK;
}

static atomic_uint opens, creates, sends, media_sends;
static atomic_bool block, entered;
static atomic_size_t text_length;
esp_err_t agent_host_session_open(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id)
{
    assert(h && ctx); atomic_fetch_add(&opens, 1);
    return id < 3000000000U ? ESP_ERR_NOT_FOUND : ESP_OK;
}

esp_err_t agent_host_session_create(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                    claw_agent_session_persistence_t persistence, uint32_t *id)
{
    (void)persistence; assert(h && ctx);
    *id = 3000000000U + atomic_fetch_add(&creates, 1); return ESP_OK;
}

esp_err_t agent_host_session_delete(agent_host_handle_t h, const claw_execution_context_t *ctx, uint32_t id)
{
    (void)h;
    (void)ctx;
    (void)id;
    return ESP_OK;
}

esp_err_t agent_host_session_list(agent_host_handle_t h, const claw_execution_context_t *ctx,
                                  uint32_t *ids, size_t capacity, size_t *count)
{
    (void)h; (void)ctx; *count = 512;
    if (ids) {
        assert(capacity >= 512);
        for (unsigned i = 0; i < 512; ++i) {
            ids[i] = 3000000000U + i;
        }
    }
    return ESP_OK;
}

esp_err_t claw_im_catalog_note(claw_im_catalog_handle_t h, uint32_t id, const char *channel, const char *chat,
                               const char *text)
{
    (void)h;
    (void)id;
    (void)channel;
    (void)chat;
    (void)text;
    return ESP_OK;
}

static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    return ESP_OK;
}

static esp_err_t send(const claw_im_gateway_message_t *message, void *ctx)
{
    (void)ctx;
    assert(!strcmp(message->channel, "web") && !strcmp(message->chat_id, "host-chat"));
    assert(message->control && message->control->deadline_us > 0);
    assert(claw_im_gateway_remaining_ms(message->control, 120000) <= 5000);
    atomic_fetch_add(&sends, 1); atomic_store(&text_length, strlen(message->message));
    atomic_store(&entered, true);
    while (atomic_load(&block)) {
        esp_err_t err = claw_im_gateway_check_control(message->control);
        if (err != ESP_OK) {
            return err;
        }
        usleep(1000);
    }
    return !strcmp(message->message, "fail") ? ESP_FAIL : ESP_OK;
}

static esp_err_t media(const claw_im_gateway_media_t *request, void *ctx)
{
    (void)ctx;
    assert(request->control && claw_im_gateway_check_control(request->control) == ESP_OK);
    assert(!strcmp(request->channel, "web") && !strcmp(request->chat_id, "host-chat"));
    assert(!strncmp(request->path, roots[CLAW_PATH_DATA], strlen(roots[CLAW_PATH_DATA])));
    atomic_fetch_add(&media_sends, 1); return ESP_OK;
}

static claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .principal = "model", .session_id = 42,
                                           .channel = "web", .chat_id = "host-chat"
                                          };
static char *run(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status, size_t inline_bytes)
{
    claw_lua_request_t request = {.code = code, .max_inline_result_bytes = inline_bytes};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    claw_lua_job_snapshot_t result = {0};
    assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
    if (result.status != status) {
        fprintf(stderr, "Unexpected IM result: %s\n", result.json);
    }
    assert(result.status == status);
    char *json = result.json; result.json = NULL;
    claw_lua_runtime_snapshot_free(&result); return json;
}

static void check(claw_lua_runtime_handle_t runtime, const char *code, claw_lua_job_status_t status, const char *fragment)
{
    char *json = run(runtime, code, status, 65536);
    if (!strstr(json, fragment)) {
        fprintf(stderr, "Missing %s in %s\n", fragment, json);
    }
    assert(strstr(json, fragment)); free(json);
}

static void cancellation(claw_lua_runtime_handle_t runtime, bool cancel)
{
    atomic_store(&entered, false); atomic_store(&block, true);
    claw_lua_request_t request = {.code = "return require('im').send_message{message='wait'}",
                                  .timeout_ms = cancel ? 3000 : 50, .timeout_set = true
                                 };
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    while (!atomic_load(&entered)) {
        usleep(1000);
    }
    if (cancel) {
        check(runtime, "return require('im').send_message{message='busy'}", CLAW_LUA_JOB_FAILED, "invalid_state");
    }
    if (cancel) {
        assert(claw_lua_runtime_cancel(runtime, id, &context) == ESP_OK);
    }
    claw_lua_job_snapshot_t result = {0};
    assert(claw_lua_runtime_wait(runtime, id, &context, 3000, &result) == ESP_OK);
    assert(result.status == (cancel ? CLAW_LUA_JOB_STOPPED : CLAW_LUA_JOB_TIMEOUT));
    claw_lua_runtime_snapshot_free(&result); atomic_store(&block, false);
    check(runtime, "return require('im').send_message{message='after-stop'}", CLAW_LUA_JOB_DONE, "accepted");
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    char *data, *system, *results, *code;
    assert(asprintf(&data, "%s/data", argv[1]) > 0); assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0);
    mkdir(data, 0700); mkdir(system, 0700);
    roots[CLAW_PATH_DATA] = data; roots[CLAW_PATH_SYSTEM] = system;
    claw_lua_runtime_config_t config = {.max_jobs = 8, .max_concurrent = 2, .max_vm_bytes = 256 * 1024,
                                        .max_script_bytes = 65536, .max_args_bytes = 65536, .log_bytes = 256, .result_ttl_seconds = 600,
                                        .max_nested_depth = 4, .task_stack_bytes = 16384, .max_result_bytes = 65536, .max_inline_result_bytes = 65536, .result_storage_bytes = 128 * 1024,
                                        .default_timeout_ms = 5000, .system_root = system, .data_root = data, .results_dir = results
                                       };
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    claw_im_gateway_handle_t gateway;
    assert(claw_im_gateway_create(&(claw_im_gateway_config_t)CLAW_IM_GATEWAY_DEFAULT_CONFIG(), &gateway) == ESP_OK);
    const claw_im_gateway_platform_ops_t ops = {.send_message = send, .send_file = media};
    assert(claw_im_gateway_register_platform(gateway, &(claw_im_gateway_platform_config_t) {
        .channel = "web", .ops = &ops
    }) == ESP_OK);
    assert(claw_im_gateway_set_platform_enabled(gateway, "web", true) == ESP_OK);
    claw_im_session_handle_t sessions;
    assert(claw_im_session_create(&(claw_im_session_config_t) {
        .agent = (void *)1, .bindings_namespace = "im-test",
        .publish = publish
    }, &sessions) == ESP_OK);
    assert(claw_im_session_select(sessions, "web", "host-chat", UINT32_MAX) == ESP_OK);
    assert(lua_module_im_register(runtime, gateway, sessions) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    check(runtime, "return require('im').session.get()", CLAW_LUA_JOB_DONE, "4294967295");
    check(runtime, "return require('im').send_message{message=string.rep('x',40000)}", CLAW_LUA_JOB_DONE, "accepted");
    assert(atomic_load(&text_length) == 40000);
    unsigned count = atomic_load(&sends);
    check(runtime, "return require('im').send_message{message='escape',chat_id='other'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check(runtime, "return require('im').send_message{message='escape',channel='telegram'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check(runtime, "return require('im').send_message{message='bad',extra=1}", CLAW_LUA_JOB_FAILED, "unknown IM option");
    check(runtime, "return require('im').send_message{message='a\\0b'}", CLAW_LUA_JOB_FAILED, "contains NUL");
    check(runtime, "return require('im').send_message{message=string.char(255)}", CLAW_LUA_JOB_FAILED, "UTF-8");
    check(runtime, "return require('im').send_message{message=string.rep('x',65537)}", CLAW_LUA_JOB_FAILED, "too long");
    assert(atomic_load(&sends) == count);
    check(runtime, "return require('im').send_message{message='fail'}", CLAW_LUA_JOB_FAILED, "im_failed");
    check(runtime, "return require('im').session.select{session_id='3000000001'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check(runtime, "return require('im').session.command{message='/session new'}", CLAW_LUA_JOB_FAILED, "forbidden");
    assert(!atomic_load(&creates));
    context.source = CLAW_EXECUTION_MCP;
    check(runtime, "return require('im').send_message{message='escape',chat_id='other'}", CLAW_LUA_JOB_FAILED, "forbidden");
    check(runtime, "return require('im').session.command{message='/session list'}", CLAW_LUA_JOB_FAILED, "forbidden");
    context.source = CLAW_EXECUTION_MODEL; context.channel = NULL;
    check(runtime, "return require('im').send_message{channel='web',message='escape'}", CLAW_LUA_JOB_FAILED, "forbidden");
    context.channel = "web";
    check(runtime, "return require('im').send_file{path='/etc/passwd'}", CLAW_LUA_JOB_FAILED, "forbidden");
    assert(asprintf(&code, "return require('im').send_file{path='%s/test.txt'}", data) > 0);
    check(runtime, code, CLAW_LUA_JOB_DONE, "accepted"); free(code);
    assert(atomic_load(&media_sends) == 1);
    assert(asprintf(&code, "return require('im').send_image{path='%s/test.png'}", data) > 0);
    check(runtime, code, CLAW_LUA_JOB_FAILED, "unsupported"); free(code);
    char *json = run(runtime, "return string.rep('r',12000)", CLAW_LUA_JOB_DONE, 128);
    cJSON *root = cJSON_Parse(json); free(json);
    const char *path = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result_ref"), "path"));
    assert(path && asprintf(&code, "return require('im').send_file{path='%s'}", path) > 0);
    check(runtime, code, CLAW_LUA_JOB_DONE, "accepted");
    ++context.session_id;
    check(runtime, code, CLAW_LUA_JOB_FAILED, "forbidden");
    --context.session_id; free(code); cJSON_Delete(root);
    cancellation(runtime, true); cancellation(runtime, false);
    context.source = CLAW_EXECUTION_ROUTER;
    check(runtime, "return require('im').session.select{session_id='3000000001'}", CLAW_LUA_JOB_DONE, "3000000001");
    check(runtime, "return require('im').session.select{session_id=4}", CLAW_LUA_JOB_FAILED, "not_found");
    check(runtime, "return require('im').session.get()", CLAW_LUA_JOB_DONE, "3000000001");
    check(runtime, "return require('im').session.command{message='/session new'}", CLAW_LUA_JOB_DONE, "Started a new");
    assert(atomic_load(&creates) == 1);
    check(runtime, "local s=assert(require('im').session.command{message='/session list'}); "
          "assert(#s>4096 and s:find('3000000511')); return true", CLAW_LUA_JOB_DONE, "true");
    // Repeated VM allocation failures do not leak borrowed service ownership or budgeted command output.
    for (unsigned i = 0; i < 8; ++i) {
        check(runtime, "local s=assert(require('im').session.command{message='/session list'}); "
              "return s..string.rep('x',1000000)", CLAW_LUA_JOB_FAILED, "memory");
    }
    check(runtime, "return require('im').session.get()", CLAW_LUA_JOB_DONE, "3000000000");
    assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(claw_im_gateway_stop(gateway, 1000) == ESP_OK);
    assert(claw_im_gateway_unregister_platform(gateway, "web") == ESP_OK);
    assert(claw_im_gateway_delete(gateway) == ESP_OK);
    assert(claw_im_session_delete(sessions) == ESP_OK);
    free(blob); free(data); free(system); free(results);
    puts("PASS: Lua IM authority, full text/commands, native selection, path scope, cancellation and OOM cleanup");
}
