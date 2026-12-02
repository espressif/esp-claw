/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Exercise production job/VM/result code with concurrent threads and real files.
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "claw_lua_value.h"
#include "lauxlib.h"
#include "lua_module_thread.h"

static atomic_uint s_effects;
static atomic_uint s_cleanup_count;
static const char *s_mount_root;
void host_advance_time(int64_t us);
void host_fail_next_task(void);
int luaopen_image(lua_State *L);
int host_open_frame_probe(lua_State *L);

int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode)
{
    // ESP-IDF FATFS rejects mkdir on the mounted DATA root with EINVAL.
    if (s_mount_root && !strcmp(path, s_mount_root)) {
        errno = EINVAL;
        return -1;
    }
    return __real_mkdir(path, mode);
}

typedef struct {
    claw_lua_runtime_handle_t runtime;
    const claw_execution_context_t *context;
    atomic_uint count;
    claw_lua_job_status_t expected;
    char *json;
} completion_probe_t;

static void completed(const char *id, claw_lua_job_status_t status, void *ctx)
{
    completion_probe_t *probe = ctx;
    assert(status == probe->expected);
    assert(atomic_load(&s_cleanup_count) > 0); // VM cleanup precedes completion.
    claw_lua_job_snapshot_t snapshot;
    assert(claw_lua_runtime_get(probe->runtime, id, probe->context, &snapshot) == ESP_OK);
    assert(snapshot.status == status);
    probe->json = snapshot.json; // Snapshot has its own native allocation.
    claw_lua_job_id_t replacement_id;
    const claw_lua_request_t replacement = {.code = "return true", .exclusive = "completion-probe", .replace = true};
    // The completed record stays active/pinned during callbacks. Replacement
    // must wait without changing its terminal status back to STOPPING.
    assert(claw_lua_runtime_submit(probe->runtime, &replacement, probe->context, replacement_id) == CLAW_LUA_ERR_BUSY);
    assert(claw_lua_runtime_get(probe->runtime, id, probe->context, &snapshot) == ESP_OK);
    assert(snapshot.status == status);
    claw_lua_runtime_snapshot_free(&snapshot);
    atomic_fetch_add(&probe->count, 1);
}

static void test_completion(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *context)
{
    completion_probe_t *probe = calloc(1, sizeof(*probe));
    assert(probe);
    probe->runtime = runtime; probe->context = context;
    static const struct {
        const char *code;
        claw_lua_job_status_t status;
    } cases[] = {
        {"return false", CLAW_LUA_JOB_DONE}, {"error('failed')", CLAW_LUA_JOB_FAILED},
        {"while true do end", CLAW_LUA_JOB_TIMEOUT}, {"while true do end", CLAW_LUA_JOB_STOPPED},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        probe->expected = cases[i].status;
        claw_lua_request_t request = {.code = cases[i].code, .timeout_set = true, .timeout_ms = 30,
                                      .on_complete = completed, .completion_ctx = probe, .exclusive = "completion-probe"
                                     };
        claw_lua_job_id_t id;
        esp_err_t submitted = CLAW_LUA_ERR_BUSY;
        for (unsigned n = 0; n < 1000 && submitted == CLAW_LUA_ERR_BUSY; ++n) {
            submitted = claw_lua_runtime_submit(runtime, &request, context, id);
            if (submitted == CLAW_LUA_ERR_BUSY) {
                usleep(1000);
            }
        }
        assert(submitted == ESP_OK);
        if (cases[i].status == CLAW_LUA_JOB_STOPPED) {
            assert(claw_lua_runtime_cancel(runtime, id, context) == ESP_OK);
        }
        for (unsigned n = 0; n < 5000 && atomic_load(&probe->count) <= i; n++) {
            usleep(1000);
        }
        assert(atomic_load(&probe->count) == i + 1);
        assert(probe->json && strstr(probe->json, id));
        free(probe->json); probe->json = NULL;
    }
    claw_lua_request_t rejected = {.code = "return true", .path = "/system/a.lua", .on_complete = completed, .completion_ctx = probe};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &rejected, context, id) == ESP_ERR_INVALID_ARG);
    rejected.path = NULL;
    host_fail_next_task();
    assert(claw_lua_runtime_submit(runtime, &rejected, context, id) == ESP_ERR_NO_MEM);
    assert(atomic_load(&probe->count) == 4);
    free(probe);
}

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
    if (err != ESP_OK) {
        return luaL_error(L, "child rejected: %d", err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int probe_start(lua_State *L)
{
    claw_lua_request_t request = {.code = luaL_checkstring(L, 1), .name = luaL_optstring(L, 2, NULL),
                                  .timeout_ms = 0, .timeout_set = true
                                 };
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_runtime_start_child(L, &request, id);
    if (err != ESP_OK) {
        return luaL_error(L, "start rejected: %d", err);
    }
    lua_pushstring(L, id);
    return 1;
}

static int probe_cancel(lua_State *L)
{
    esp_err_t err = claw_lua_runtime_cancel(claw_lua_runtime_from_state(L), luaL_checkstring(L, 1), claw_lua_runtime_context(L));
    if (err != ESP_OK) {
        return luaL_error(L, "cancel rejected: %d", err);
    }
    return 0;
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
        {"effect", probe_effect}, {"child", probe_child}, {"start", probe_start}, {"cancel", probe_cancel}, {"block", probe_block}, {NULL, NULL},
    };
    luaL_newlib(L, functions);
    return 1;
}

static int host_sleep(lua_State *L)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    while (ms > 0 && !claw_lua_runtime_stop_requested(L)) {
        usleep(1000);
        --ms;
    }
    return 0;
}

static int host_time_open(lua_State *L)
{
    lua_newtable(L); lua_pushcfunction(L, host_sleep); lua_setfield(L, -2, "sleep_ms");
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
            if (snapshot.status != expected) {
                fprintf(stderr, "unexpected result: %s\n", snapshot.json);
            }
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

static void write_file(const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");
    assert(file && fputs(text, file) >= 0 && !fclose(file));
}

// Standard library surface of a file job; environment/main.lua is copied in by run_tests.py.
static void test_script_environment(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *context,
                                    const char *data, const char *system, const char *root)
{
    static const char *const files[][2] = {
        {"mod.lua", "return (... or 0) + 1"}, {"env.lua", "return value"}, {"bin.lua", "\x1bLua"},
        {"helper.lua", "return 'helper'"}, {"pkg/init.lua", "return 'init'"},
    };
    char *dir = NULL, *path = NULL, *outside = NULL, *args = NULL, *tail = NULL;
    assert(asprintf(&dir, "%s/environment/pkg", data) > 0 && asprintf(&outside, "%s/outside.lua", root) > 0);
    assert(!mkdir(dir, 0700) || errno == EEXIST);
    free(dir);
    assert(asprintf(&dir, "%s/environment", data) > 0);
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        assert(asprintf(&path, "%s/%s", dir, files[i][0]) > 0);
        write_file(path, files[i][1]);
        free(path);
    }
    write_file(outside, "return 1");
    assert(asprintf(&path, "%s/main.lua", dir) > 0);
    assert(asprintf(&args, "{\"outside\":\"%s\",\"system\":\"%s\",\"root\":\"%s\"}", outside, system, root) > 0);
    claw_lua_request_t request = {.path = path, .args_json = args};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, context, id) == ESP_OK);
    free(wait_job(runtime, id, context, CLAW_LUA_JOB_DONE));
    // A script replacing the file finalizer must not keep runtime slots after its job ends.
    char *leak = NULL;
    assert(asprintf(&leak, "local mt=getmetatable(io.stdout); mt.__gc=function() end; mt.__close=mt.__gc; "
                    "for _=1,4 do assert(io.open('%s/mod.lua')) end; return true", dir) > 0);
    free(run(runtime, context, leak, CLAW_LUA_JOB_DONE));
    free(run(runtime, context, leak, CLAW_LUA_JOB_DONE));
    free(leak);
    // print flushes pending io.write output first; stderr shares the job log.
    assert(claw_lua_runtime_tail(runtime, id, context, 0, 256, &tail) == ESP_OK);
    assert(strstr(tail, "wp\\ne\\n"));
    free(tail); free(dir); free(path); free(outside); free(args);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    setvbuf(stdout, NULL, _IONBF, 0);
    char *data = NULL, *system = NULL, *results = NULL, *temp = NULL;
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&temp, "%s/temp", argv[1]) > 0);
    assert(asprintf(&results, "%s/data/runtime/results", argv[1]) > 0);
    s_mount_root = data;
    claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536,
        .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 32768, .max_inline_result_bytes = 8192,
        .log_bytes = 256, .result_storage_bytes = 32768,
        .result_ttl_seconds = 600, .default_timeout_ms = 1000, .max_nested_depth = 4,
        .task_stack_bytes = 16384, .system_root = system, .data_root = data, .temp_root = temp, .results_dir = results,
    };
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "probe", probe_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "image", luaopen_image, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "frame_probe", host_open_frame_probe, NULL, NULL) == ESP_OK);
    assert(lua_module_thread_register(runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "time", host_time_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_cleanup(runtime, probe_cleanup) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "late", probe_open, NULL, NULL) == ESP_ERR_INVALID_STATE);
    claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .principal = "test", .session_id = 1, .agent_id = 42};
    test_completion(runtime, &context);
    char *invalid_text = run(runtime, &context, "local t=require('thread'); assert(not pcall(t.start,'/system/a.lua',{}, {name=12})); assert(not pcall(t.start,'/system/a.lua',{}, {name='a\\0b'})); return true", CLAW_LUA_JOB_DONE);
    free(invalid_text);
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

    // Lua 5.5 warnings are on by default, honor @off/@on, and surface finalizer errors.
    claw_lua_request_t warn_log = {.code = "warn('a','b'); warn('@off'); warn('hidden'); warn('@on'); "
                                           "setmetatable({}, {__gc=function() error('gc boom') end}); collectgarbage(); return true"
                                  };
    claw_lua_job_id_t warn_id;
    assert(claw_lua_runtime_submit(runtime, &warn_log, &context, warn_id) == ESP_OK);
    json = wait_job(runtime, warn_id, &context, CLAW_LUA_JOB_DONE); free(json);
    char *warn_tail = NULL;
    assert(claw_lua_runtime_tail(runtime, warn_id, &context, 0, 256, &warn_tail) == ESP_OK);
    assert(strstr(warn_tail, "Lua warning: ab\\n") && !strstr(warn_tail, "hidden"));
    assert(strstr(warn_tail, "Lua warning: error in __gc (") && strstr(warn_tail, "gc boom)\\n"));
    free(warn_tail);

    json = run(runtime, &context, "error(setmetatable({}, {__tostring=function() return 'custom failure' end}))", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "custom failure")); free(json);
    json = run(runtime, &context, "error({})", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "(error object is a table value)")); free(json);
    json = run(runtime, &context, "assert(nil, {code='busy', message='all slots in use'})", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "busy: all slots in use")); free(json);
    json = run(runtime, &context, "error({message='no code'})", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "\"message\":\"no code\\n")); free(json);
    json = run(runtime, &context, "return json.null", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "global 'json' is nil; modules are not globals, load it with local json = require('json')")); free(json);
    json = run(runtime, &context, "cache = cache or {hit=true}; return undefined_name == nil and cache.hit", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":true")); free(json);

    // A write that straddles the ring end keeps exactly the newest log_bytes bytes.
    claw_lua_request_t wrap_log = {.code = "print(string.rep('a',200)); print(string.rep('b',100)); return true"};
    claw_lua_job_id_t wrap_id;
    assert(claw_lua_runtime_submit(runtime, &wrap_log, &context, wrap_id) == ESP_OK);
    json = wait_job(runtime, wrap_id, &context, CLAW_LUA_JOB_DONE); free(json);
    char *wrap_tail = NULL;
    char wrap_expected[300] = "\"log\":\"";
    size_t wrap_used = strlen(wrap_expected);
    memset(wrap_expected + wrap_used, 'a', 154); wrap_used += 154;
    memcpy(wrap_expected + wrap_used, "\\n", 2); wrap_used += 2;
    memset(wrap_expected + wrap_used, 'b', 100); wrap_used += 100;
    memcpy(wrap_expected + wrap_used, "\\n\"", 4);
    assert(claw_lua_runtime_tail(runtime, wrap_id, &context, 0, 256, &wrap_tail) == ESP_OK);
    assert(strstr(wrap_tail, wrap_expected) && strstr(wrap_tail, "\"log_truncated\":true"));
    free(wrap_tail);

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
    claw_execution_context_t router = {.source = CLAW_EXECUTION_ROUTER, .principal = "router"};
    claw_lua_job_id_t extra, rejected_id;
    // A router job uses its reserved slot, then borrows ordinary capacity.
    // Mixed traffic must still stay within max_concurrent + one reserved slot.
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    for (unsigned i = 0; i < 4; ++i) {
        assert(claw_lua_runtime_submit(runtime, &request, &router, ids[i]) == ESP_OK);
    }
    assert(claw_lua_runtime_submit(runtime, &request, &router, rejected_id) == CLAW_LUA_ERR_BUSY);
    assert(claw_lua_runtime_submit(runtime, &request, &context, rejected_id) == CLAW_LUA_ERR_BUSY);
    for (unsigned i = 0; i < 4; ++i) {
        assert(claw_lua_runtime_cancel(runtime, ids[i], &router) == ESP_OK);
    }
    assert(claw_lua_runtime_cancel(runtime, extra, &context) == ESP_OK);
    for (unsigned i = 0; i < 4; ++i) {
        json = wait_job(runtime, ids[i], &router, CLAW_LUA_JOB_STOPPED);
        free(json);
    }
    json = wait_job(runtime, extra, &context, CLAW_LUA_JOB_STOPPED); free(json);
    for (unsigned i = 0; i < 4; ++i) {
        assert(claw_lua_runtime_submit(runtime, &request, &context, ids[i]) == ESP_OK);
    }
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) != ESP_OK);
    json = run(runtime, &router, "return 'control alive'", CLAW_LUA_JOB_DONE); free(json);
    assert(claw_lua_runtime_delete(runtime) == ESP_ERR_INVALID_STATE);
    assert(claw_lua_runtime_cancel_all(runtime, NULL, &context) == ESP_OK);
    for (unsigned i = 0; i < 4; ++i) {
        json = wait_job(runtime, ids[i], &context, CLAW_LUA_JOB_STOPPED);
        free(json);
    }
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
    // Detached descendants inherit deadline and allocation budget even after the parent exits.
    request = (claw_lua_request_t) {
        .code = "return require('probe').start('while true do end','deadline-child')", .timeout_set = true, .timeout_ms = 30
    };
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    json = wait_job(runtime, extra, &context, CLAW_LUA_JOB_DONE); free(json);
    json = wait_job(runtime, "deadline-child", &context, CLAW_LUA_JOB_TIMEOUT); free(json);
    request = (claw_lua_request_t) {
        .code = "require('probe').start('while true do end','cancel-child'); while true do end", .timeout_set = true, .timeout_ms = 0
    };
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    for (unsigned i = 0; i < 1000; ++i) {
        if (claw_lua_runtime_get(runtime, "cancel-child", &context, &snapshot) == ESP_OK) {
            claw_lua_runtime_snapshot_free(&snapshot);
            break;
        }
        usleep(1000);
    }
    assert(claw_lua_runtime_cancel(runtime, extra, &context) == ESP_OK);
    json = wait_job(runtime, extra, &context, CLAW_LUA_JOB_STOPPED); free(json);
    json = wait_job(runtime, "cancel-child", &context, CLAW_LUA_JOB_STOPPED); free(json);
    json = run(runtime, &context, "local p=require('probe'); local id=p.start('while true do end'); p.cancel(id); p.block(); return 'parent alive'", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "parent alive")); free(json);
    json = run(runtime, &context, "local keep=string.rep('x',350000); require('probe').start([[return string.rep('y',350000)]],'budget-child'); require('probe').block(); return #keep", CLAW_LUA_JOB_DONE);
    free(json);
    json = wait_job(runtime, "budget-child", &context, CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "memory")); free(json);
    // os.exit ends the job; pcall and coroutines only postpone it.
    json = run(runtime, &context, "pcall(os.exit, true); while true do end", CLAW_LUA_JOB_DONE);
    assert(strstr(json, "\"value\":null")); free(json);
    json = run(runtime, &context, "coroutine.resume(coroutine.create(os.exit), 3); while true do end", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "exited with status 3")); free(json);
    json = run(runtime, &context, "os.exit(false)", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "exited with status 1")); free(json);
    json = run(runtime, &context, "x = setmetatable({}, {__gc = function() os.exit(7) end}); return true", CLAW_LUA_JOB_FAILED);
    assert(strstr(json, "exited with status 7")); free(json);
    // A synchronous child is its own script: its exit status reaches the parent as the child's result.
    json = run(runtime, &context, "local p=require('probe'); local ok=p.child('os.exit(true)'); local bad=p.child('os.exit(5)'); "
               "assert(ok.ok and not bad.ok and bad.error.message=='script exited with status 5'); return 'parent alive'",
               CLAW_LUA_JOB_DONE);
    assert(strstr(json, "parent alive")); free(json);
    json = run(runtime, &context, "local ok,tb=xpcall(function() error('boom') end, debug.traceback); "
               "assert(not ok and tb:find('boom',1,true) and tb:find('stack traceback',1,true)); local t={}; "
               "assert(debug.traceback(t)==t and debug.traceback():find('stack traceback',1,true)); return true",
               CLAW_LUA_JOB_DONE); free(json);
    test_script_environment(runtime, &context, data, system, argv[1]);
    const claw_lua_request_t recipient = {.code = "local i=require('thread').ipc; assert(i.wait({'inbox'}).inbox); return i.self():recv()", .timeout_ms = 5000, .timeout_set = true};
    claw_lua_job_id_t recipient_id;
    assert(claw_lua_ipc_submit(runtime, &recipient, &context, &(claw_lua_ipc_config_t) {
        .depth = 1, .item_bytes = 8
    }, recipient_id, NULL) == ESP_OK);
    char *sender = NULL;
    assert(asprintf(&sender, "local tx,e=require('thread').ipc.open('%s'); assert(not tx and e.code=='not_found'); return true", recipient_id) > 0);
    free(run(runtime, &other, sender, CLAW_LUA_JOB_DONE));
    claw_execution_context_t foreign = context;
    foreign.principal = "different principal";
    free(run(runtime, &foreign, sender, CLAW_LUA_JOB_DONE));
    free(sender);
    assert(asprintf(&sender, "return assert(require('thread').ipc.open('%s')):send('done')", recipient_id) > 0);
    free(run(runtime, &context, sender, CLAW_LUA_JOB_DONE));
    free(sender);
    free(wait_job(runtime, recipient_id, &context, CLAW_LUA_JOB_DONE));
    const char *cases[] = {"api", "ipc_flow", "ipc_pinned", "run_args", "full_flow", "job_named_replace", "job_exclusive", "queue_semantics",
                           "semaphore_counting", "lock_contention", "stop_queue", "stop_lock", "invalid_args_opts", "sync_errors", "stability_cycles", "concurrency", "cleanup_all"
                          };
    char *harness = NULL;
    assert(asprintf(&harness, "%s/thread_test/harness.lua", data) > 0);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char *args_json = NULL;
        assert(asprintf(&args_json, "{\"case\":\"%s\",\"base\":\"%s/thread_test\"}", cases[i], data) > 0);
        request = (claw_lua_request_t) {
            .path = harness, .args_json = args_json, .timeout_ms = 20000, .timeout_set = true
        };
        assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
        free(args_json);
        json = wait_job(runtime, extra, &context, CLAW_LUA_JOB_DONE); free(json);
        printf("thread integration case passed: %s\n", cases[i]);
    }
    free(harness);
    char *frame_test = NULL;
    assert(asprintf(&frame_test, "%s/thread_test/frame_transfer.lua", data) > 0);
    request = (claw_lua_request_t) {
        .path = frame_test, .timeout_ms = 5000, .timeout_set = true
    };
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    free(wait_job(runtime, extra, &context, CLAW_LUA_JOB_DONE));
    free(frame_test);
    assert(asprintf(&frame_test, "%s/thread_test/frame_transform.lua", data) > 0);
    request = (claw_lua_request_t) {
        .path = frame_test, .timeout_ms = 5000, .timeout_set = true
    };
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    free(wait_job(runtime, extra, &context, CLAW_LUA_JOB_DONE));
    free(frame_test);
    char *benchmark = NULL;
    assert(asprintf(&benchmark, "%s/thread_test/thread_ipc_benchmark.lua", data) > 0);
    request = (claw_lua_request_t) {
        .path = benchmark, .args_json = "{\"count\":10000}", .timeout_set = true, .timeout_ms = 120000
    };
    assert(claw_lua_runtime_submit(runtime, &request, &context, extra) == ESP_OK);
    claw_lua_job_snapshot_t measured;
    assert(claw_lua_runtime_wait(runtime, extra, &context, 125000, &measured) == ESP_OK);
    printf("IPC host benchmark: %s\n", measured.json);
    assert(measured.status == CLAW_LUA_JOB_DONE);
    cJSON *report = cJSON_Parse(measured.json);
    const cJSON *rows = cJSON_GetObjectItem(report, "value");
    assert(cJSON_GetArraySize(rows) == 8);
    const cJSON *row = NULL;
    cJSON_ArrayForEach(row, rows) {
        assert(cJSON_GetNumberValue(cJSON_GetObjectItem(row, "count")) == 10000);
        assert(cJSON_GetNumberValue(cJSON_GetObjectItem(row, "peak_queued")) == 1);
        const char *mode = cJSON_GetStringValue(cJSON_GetObjectItem(row, "mode"));
        if (!strcmp(mode, "lua_to_lua") || !strcmp(mode, "c_to_lua")) {
            assert(cJSON_GetNumberValue(cJSON_GetObjectItem(row, "backing_allocations")) == 0);
        }
    }
    cJSON_Delete(report);
    claw_lua_runtime_snapshot_free(&measured);
    free(benchmark);
    json = run(runtime, &context, "assert(require('thread').sync.queue_create('private')); return true", CLAW_LUA_JOB_DONE); free(json);
    json = run(runtime, &other, "local q=require('thread').sync; local v,e=q.queue_recv('private',0); assert(v==nil and e=='not_found'); assert(q.queue_create('private')); return true", CLAW_LUA_JOB_DONE); free(json);
    json = run(runtime, &context, "local s=require('thread').sync; assert(s.lock_create('exit-lock')); assert(coroutine.resume(coroutine.create(function() assert(s.lock('exit-lock',0)) end))); return true", CLAW_LUA_JOB_DONE); free(json);
    json = run(runtime, &context, "local s=require('thread').sync; assert(s.lock('exit-lock',100)); assert(s.unlock('exit-lock')); assert(s.lock_delete('exit-lock')); return true", CLAW_LUA_JOB_DONE); free(json);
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
    free(data); free(system); free(results); free(temp);
    puts("Lua runtime lifecycle, isolation, nested execution and result contracts passed");
    return 0;
}
