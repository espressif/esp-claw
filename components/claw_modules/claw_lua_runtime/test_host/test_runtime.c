// Exercise production job/VM/result code with concurrent threads and real files.
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "lauxlib.h"

static atomic_uint s_effects;
static atomic_uint s_cleanup_count;
void host_advance_time(int64_t us);

static int probe_effect(lua_State *L)
{
    (void)L;
    atomic_fetch_add(&s_effects, 1);
    return 0;
}

static int probe_child(lua_State *L)
{
    claw_lua_request_t request = {.code = luaL_checkstring(L, 1)};
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_run_child(L, &request, &json);
    if (err != ESP_OK) return luaL_error(L, "child rejected: %d", err);
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int probe_block(lua_State *L)
{
    (void)L;
    usleep(100000);
    return 0;
}

static int probe_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"effect", probe_effect}, {"child", probe_child}, {"block", probe_block}, {NULL, NULL},
    };
    luaL_newlib(L, functions);
    return 1;
}

static void probe_cleanup(lua_State *L)
{
    assert(claw_lua_runtime_context(L));
    assert(claw_lua_current_owner_tag());
    atomic_fetch_add(&s_cleanup_count, 1);
}

static void probe_failed_cleanup(lua_State *L)
{
    luaL_error(L, "cleanup refused");
}

static char *wait_job(claw_lua_runtime_handle_t runtime, const char *id, const claw_execution_context_t *context,
                      claw_lua_job_status_t expected)
{
    for (unsigned i = 0; i < 5000; ++i) {
        claw_lua_job_snapshot_t snapshot;
        assert(claw_lua_runtime_get(runtime, id, context, &snapshot) == ESP_OK);
        if (claw_lua_job_status_terminal(snapshot.status)) {
            if (snapshot.status != expected) fprintf(stderr, "unexpected result: %s\n", snapshot.json);
            assert(snapshot.status == expected);
            return snapshot.json;
        }
        claw_lua_runtime_snapshot_free(&snapshot);
        usleep(1000);
    }
    assert(!"job did not complete");
    return NULL;
}

static char *run(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *context,
                  const char *code, claw_lua_job_status_t expected)
{
    claw_lua_job_id_t id;
    char *owned = strdup(code);
    claw_lua_request_t request = {.code = owned};
    assert(claw_lua_runtime_submit(runtime, &request, context, id) == ESP_OK);
    memset(owned, 'x', strlen(owned)); // Submit must own its copy.
    free(owned);
    return wait_job(runtime, id, context, expected);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    char *data = NULL, *system = NULL, *results = NULL;
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/data/runtime/results", argv[1]) > 0);
    claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536,
        .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 32768, .max_inline_result_bytes = 1024,
        .log_bytes = 256, .result_storage_bytes = 32768,
        .result_ttl_seconds = 600, .default_timeout_ms = 1000, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .system_root = system, .data_root = data, .results_dir = results,
    };
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "probe", probe_open, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_cleanup(runtime, probe_cleanup) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "late", probe_open, NULL) == ESP_ERR_INVALID_STATE);
    claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .principal = "test", .session_id = 1};
    char *json = run(runtime, &context, "return {value=16777217, text='a\\0b', empty=require('json').array({})}", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":16777217") && strstr(json, "a\\u0000b") && strstr(json, "\"empty\":[]"));
    free(json);
    json = run(runtime, &context, "return nil, {code='offline',message='search unavailable'}", CLAW_LUA_JOB_FAILED);
    cJSON *business = cJSON_Parse(json);
    assert(business && !strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(business, "error"), "code")), "offline"));
    cJSON_Delete(business); free(json);
    json = run(runtime, &context, "return false", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":false")); free(json);
    json = run(runtime, &context, "return nil, 'offline'", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "module_error")); free(json);
    json = run(runtime, &context, "return nil, {unexpected=true}", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "invalid_return")); free(json);
    json = run(runtime, &context, "return 1,2,3", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "invalid_return")); free(json);
    json = run(runtime, &context, "error('script failure')", CLAW_LUA_JOB_FAILED); free(json);
    json = run(runtime, &context, "return require('probe').child(\"return string.rep('x',9000)\").value:len()", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":9000")); free(json);
    json = run(runtime, &context, "return require('probe').child([[return require('probe').child('return true').value]]).value", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":true")); free(json);

    claw_lua_request_t binary_log = {.code = "print('a\\0b'); print('\\255'); return true"};
    claw_lua_job_id_t binary_id;
    assert(claw_lua_runtime_submit(runtime, &binary_log, &context, binary_id) == ESP_OK);
    json = wait_job(runtime, binary_id, &context, CLAW_LUA_JOB_DONE); free(json);
    char *binary_tail = NULL;
    assert(claw_lua_runtime_tail(runtime, binary_id, &context, 0, 4, &binary_tail) == ESP_OK);
    assert(strstr(binary_tail, "a\\u0000b") && strstr(binary_tail, "\"log_encoding\":\"utf-8\""));
    free(binary_tail);
    assert(claw_lua_runtime_tail(runtime, binary_id, &context, 4, 4, &binary_tail) == ESP_OK);
    assert(strstr(binary_tail, "\"log_encoding\":\"base64\""));
    free(binary_tail);

    claw_lua_request_t request = {.code = "print(string.rep('log',2000)); return string.rep('x',9000)"};
    claw_lua_job_id_t large_id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, large_id) == ESP_OK);
    json = wait_job(runtime, large_id, &context, CLAW_LUA_JOB_DONE);
    cJSON *root = cJSON_Parse(json);
    assert(root && cJSON_IsTrue(cJSON_GetObjectItem(root, "log_truncated")));
    const cJSON *reference = cJSON_GetObjectItem(root, "result_ref");
    assert(reference);
    char *result_path = strdup(cJSON_GetStringValue(cJSON_GetObjectItem(reference, "path")));
    cJSON_Delete(root); free(json);
    FILE *file = fopen(result_path, "rb");
    assert(file && !fseek(file, 0, SEEK_END) && ftell(file) == 9002);
    fclose(file);
    char *tail = NULL;
    assert(claw_lua_runtime_tail(runtime, large_id, &context, 0, 64, &tail) == ESP_OK);
    assert(strstr(tail, "\"log_truncated\":true")); free(tail);
    claw_execution_context_t other = context;
    other.session_id = 2;
    claw_lua_job_snapshot_t snapshot;
    assert(claw_lua_runtime_get(runtime, large_id, &other, &snapshot) == ESP_ERR_NOT_FOUND);
    assert(claw_lua_runtime_cancel(runtime, large_id, &other) == ESP_ERR_NOT_FOUND);

    for (unsigned i = 0; i < 12; ++i) {
        json = run(runtime, &context, "return true", CLAW_LUA_JOB_DONE); free(json);
    }
    assert(access(result_path, R_OK) == 0); // Job eviction must not delete the result.
    json = run(runtime, &context, "require('probe').effect(); return string.rep('y',30000)", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "result_delivery_failed") && atomic_load(&s_effects) == 1); free(json);
    host_advance_time(INT64_C(601000000));
    json = run(runtime, &context, "return string.rep('y',30000)", CLAW_LUA_JOB_DONE); free(json);
    assert(access(result_path, F_OK) != 0);
    free(result_path);

    claw_lua_job_id_t ids[4];
    request.code = "while true do end";
    request.timeout_ms = 10000;
    request.timeout_set = true;
    for (unsigned i = 0; i < 4; ++i) assert(claw_lua_runtime_submit(runtime, &request, &context, ids[i]) == ESP_OK);
    claw_lua_job_id_t extra;
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) != ESP_OK);
    claw_execution_context_t router = {.source = CLAW_EXECUTION_ROUTER, .principal = "router"};
    json = run(runtime, &router, "return 'control alive'", CLAW_LUA_JOB_DONE); free(json);
    assert(claw_lua_runtime_delete(runtime) == ESP_ERR_INVALID_STATE);
    assert(claw_lua_runtime_cancel_all(runtime, NULL, &context) == ESP_OK);
    for (unsigned i = 0; i < 4; ++i) { json = wait_job(runtime, ids[i], &context, CLAW_LUA_JOB_STOPPED); free(json); }
    request.code = "require('probe').block(); return 1";
    request.timeout_ms = 10;
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    json = wait_job(runtime, extra, &context, CLAW_LUA_JOB_TIMEOUT); free(json);
    request.code = "while true do end";
    request.timeout_ms = 0;
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    assert(claw_lua_runtime_cancel(runtime, extra, &context) == ESP_OK);
    json = wait_job(runtime, extra, &context, CLAW_LUA_JOB_STOPPED); free(json);
    json = run(runtime, &context, "return string.rep('z',2000000)", CLAW_LUA_JOB_FAILED); free(json);
    assert(claw_lua_runtime_stop(runtime, 1000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(atomic_load(&s_cleanup_count) > 20);
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    assert(claw_lua_runtime_register_cleanup(runtime, probe_failed_cleanup) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    json = run(runtime, &context, "return true", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "module cleanup failed")); free(json);
    assert(claw_lua_runtime_stop(runtime, 1000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    free(data); free(system); free(results);
    puts("Lua runtime lifecycle, isolation, nested execution and result contracts passed");
    return 0;
}
