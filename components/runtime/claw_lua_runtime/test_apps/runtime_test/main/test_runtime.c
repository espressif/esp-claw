/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_lua_hw.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "claw_lua_ipc.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "claw_task.h"
#include "claw_test_runner.h"
#include "lauxlib.h"
#include "lua_module_thread.h"
#include "unity.h"

#define RUNTIME_WAIT_POLLS       5000
#define RUNTIME_POLL_TICKS       1
#define RUNTIME_BLOCK_MS         100
// The test task polls and cancels above the Lua job workers (priority 5), as a real controller would.
#define RUNTIME_CONTROL_PRIORITY 6
#define RUNTIME_STOP_TIMEOUT_MS  1000
#define RUNTIME_DIR_MODE         0700
#define RUNTIME_RESULT_TTL_S     600
#define RUNTIME_LOG_BYTES        256
#define RUNTIME_ROUTER_JOBS      4
// The environment script performs dozens of file operations, which take seconds on flash-backed FATFS.
#define RUNTIME_FILE_JOB_TIMEOUT_MS 20000
#define RUNTIME_NATIVE_BYTES        (256 * 1024)
#define RUNTIME_NATIVE_ALIGNMENT    64
#define RUNTIME_NATIVE_BLOCKS       64
// Without collector pacing, the tiny userdata would keep every block alive until the job ends.
#define RUNTIME_NATIVE_PEAK_MAX     8
#define RUNTIME_NATIVE_MT           "probe.native"

extern const char environment_lua_start[] asm("_binary_environment_lua_start");
extern const char environment_lua_end[] asm("_binary_environment_lua_end");

typedef struct {
    char *root, *data, *system, *temp, *results;
    claw_lua_runtime_config_t config;
    claw_lua_runtime_handle_t runtime;
} runtime_fixture_t;

static runtime_fixture_t s_fx;
static UBaseType_t s_saved_priority;
static atomic_uint s_effects;
static atomic_bool s_waiting;
static atomic_uint s_cleanup_count;
static atomic_bool s_fail_next_task;
static atomic_int_fast64_t s_time_offset_us;
static atomic_uint s_native_live;
static atomic_uint s_native_peak;
static const char *s_mount_root;

static const claw_execution_context_t s_context = {
    .source = CLAW_EXECUTION_MODEL, .approval_policy = CLAW_APPROVAL_ASK, .principal = "test", .session_id = 1, .agent_id = 42
};
static const claw_execution_context_t s_other = {
    .source = CLAW_EXECUTION_MODEL, .principal = "test", .session_id = 2, .agent_id = 42
};
static const claw_execution_context_t s_router = {.source = CLAW_EXECUTION_ROUTER, .principal = "router"};

int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode)
{
    // ESP-IDF FATFS rejects mkdir on a mounted root with EINVAL; DATA plays that role here.
    if (s_mount_root && !strcmp(path, s_mount_root)) {
        errno = EINVAL;
        return -1;
    }
    return __real_mkdir(path, mode);
}

int64_t __real_esp_timer_get_time(void);
int64_t __wrap_esp_timer_get_time(void)
{
    return __real_esp_timer_get_time() + atomic_load(&s_time_offset_us);
}

BaseType_t __real_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out);
BaseType_t __wrap_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    if (atomic_exchange(&s_fail_next_task, false)) {
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    return __real_claw_task_create(config, fn, arg, out);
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
    claw_lua_request_t request = {
        .code = luaL_checkstring(L, 1), .name = luaL_optstring(L, 2, NULL), .timeout_ms = 0, .timeout_set = true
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
    esp_err_t err = claw_lua_runtime_cancel(claw_lua_runtime_from_state(L), CLAW_LUA_JOB_BY_ID, luaL_checkstring(L, 1),
                                            claw_lua_runtime_context(L), NULL);
    if (err != ESP_OK) {
        return luaL_error(L, "cancel rejected: %d", err);
    }
    return 0;
}

// Requests host cancellation after a protected callback, including a pending os.exit.
static int probe_stop_after(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_settop(L, 1);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        lua_pop(L, 1);
    }
    assert(claw_lua_runtime_request_stop(L));
    return 0;
}

static int probe_block(lua_State *L)
{
    (void)L;
    vTaskDelay(pdMS_TO_TICKS(RUNTIME_BLOCK_MS));
    return 0;
}

static int native_gc(lua_State *L)
{
    void **block = lua_touserdata(L, 1);
    if (*block) {
        heap_caps_free(*block);
        *block = NULL;
        atomic_fetch_sub(&s_native_live, 1);
    }
    return 0;
}

// Returns a userdata owning a native block, and whether the block honors the requested alignment.
static int probe_native(lua_State *L)
{
    void **block = lua_newuserdatauv(L, sizeof(*block), 0);
    *block = NULL;
    if (luaL_newmetatable(L, RUNTIME_NATIVE_MT)) {
        lua_pushcfunction(L, native_gc);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    *block = claw_lua_alloc_native(L, RUNTIME_NATIVE_BYTES, RUNTIME_NATIVE_ALIGNMENT, MALLOC_CAP_8BIT);
    if (!*block) {
        return luaL_error(L, "native allocation failed");
    }
    unsigned live = atomic_fetch_add(&s_native_live, 1) + 1;
    if (live > atomic_load(&s_native_peak)) {
        atomic_store(&s_native_peak, live);
    }
    lua_pushboolean(L, (uintptr_t)*block % RUNTIME_NATIVE_ALIGNMENT == 0);
    return 2;
}

static int probe_diagnostic(lua_State *L)
{
    claw_lua_runtime_log(L, "probe.diagnostic", luaL_checkstring(L, 1));
    return 0;
}

static int probe_risky(lua_State *L)
{
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "device"); lua_setfield(L, -2, "target");
    int denied = claw_lua_runtime_require_approval(L, "probe.risky");
    if (denied) {
        return denied;
    }
    lua_pushboolean(L, true);
    return 1;
}

static int probe_hw_helpers(lua_State *L)
{
    static const char *const s_allowed[] = { "flag", "ratio", "count", NULL };
    luaL_checktype(L, 1, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, 1, s_allowed, "probe.hw");

    bool flag = claw_lua_hw_opt_bool_field(L, 1, "flag", false);
    double ratio = claw_lua_hw_opt_finite_range(L, 1, "ratio", 0.5, 0.0, 1.0);
    lua_getfield(L, 1, "count");
    lua_Integer count = lua_isnil(L, -1) ? 0 : claw_lua_hw_check_int_range(L, -1, 1, 10, "probe.hw count");
    lua_pop(L, 1);

    lua_pushboolean(L, flag);
    lua_pushnumber(L, ratio);
    lua_pushinteger(L, count);
    return 3;
}

static int probe_hw_claim_default(lua_State *L)
{
    claw_lua_hw_lease_t lease = {0};
    const char *keys[] = { "gpio:4" };
    esp_err_t err = claw_lua_hw_claim(L, &lease, NULL, keys, 1);
    if (err != ESP_OK) {
        return luaL_error(L, "claim failed: %s", esp_err_to_name(err));
    }

    claw_hw_registry_handle_t reg = claw_lua_hw_get_registry(L);
    claw_hw_entry_t entry = {0};
    size_t count = 0;
    esp_err_t qerr = claw_hw_registry_query(reg, "gpio:4", &entry, 1, &count);

    claw_lua_hw_lease_t dup = {0};
    esp_err_t conflict = claw_lua_hw_claim(L, &dup, NULL, keys, 1);
    esp_err_t rel = claw_lua_hw_release(&lease);
    bool cleared = (lease.id == CLAW_HW_CLAIM_INVALID && lease.registry == NULL);
    esp_err_t null_rel = claw_lua_hw_release(NULL);

    lua_createtable(L, 0, 5);
    lua_pushstring(L, (qerr == ESP_OK && count == 1) ? entry.owner : "");
    lua_setfield(L, -2, "owner");
    lua_pushinteger(L, conflict);
    lua_setfield(L, -2, "conflict");
    lua_pushboolean(L, rel == ESP_OK && cleared && null_rel == ESP_OK);
    lua_setfield(L, -2, "released");
    lua_pushstring(L, claw_lua_current_owner_tag() ? claw_lua_current_owner_tag() : "");
    lua_setfield(L, -2, "tag");
    return 1;
}

static int probe_open(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"effect", probe_effect}, {"child", probe_child}, {"start", probe_start}, {"cancel", probe_cancel},
        {"stop_after", probe_stop_after}, {"block", probe_block}, {"native", probe_native},
        {"diagnostic", probe_diagnostic}, {"risky", probe_risky},
        {"hw_helpers", probe_hw_helpers}, {"hw_claim_default", probe_hw_claim_default}, {NULL, NULL},
    };
    luaL_newlib(L, functions);
    return 1;
}

static int sleep_ms(lua_State *L)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    atomic_store(&s_waiting, true);
    while (ms > 0 && !claw_lua_runtime_stop_requested(L)) {
        vTaskDelay(RUNTIME_POLL_TICKS);
        --ms;
    }
    claw_lua_runtime_check_interrupt(L);
    return 0;
}

static int time_open(lua_State *L)
{
    lua_newtable(L);
    lua_pushcfunction(L, sleep_ms);
    lua_setfield(L, -2, "sleep_ms");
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

static void make_dir(const char *path)
{
    TEST_ASSERT_TRUE_MESSAGE(!mkdir(path, RUNTIME_DIR_MODE) || errno == EEXIST, path);
}

static void write_file(const char *path, const char *text, size_t length)
{
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    TEST_ASSERT_EQUAL(length, fwrite(text, 1, length, file));
    TEST_ASSERT_EQUAL(0, fclose(file));
}

static void fixture_close(void)
{
    // Reset the shared probes first: a failing delete below must not leak into the next case.
    claw_lua_runtime_handle_t runtime = s_fx.runtime;
    if (s_fx.root) {
        vTaskPrioritySet(NULL, s_saved_priority);
    }
    s_mount_root = NULL;
    free(s_fx.data);
    free(s_fx.system);
    free(s_fx.temp);
    free(s_fx.results);
    memset(&s_fx, 0, sizeof(s_fx));
    if (runtime) {
        claw_lua_runtime_stop(runtime, RUNTIME_STOP_TIMEOUT_MS);
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    }
}

void claw_test_case_teardown(void)
{
    fixture_close();
    atomic_store(&s_time_offset_us, 0);
    atomic_store(&s_fail_next_task, false);
}

// Creates the runtime with its modules registered; the cleanup hook and start are left to the case.
static void fixture_create(void)
{
    s_fx.root = (char *)claw_test_runner_root();
    s_saved_priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, RUNTIME_CONTROL_PRIORITY);
    TEST_ASSERT(asprintf(&s_fx.data, "%s/data", s_fx.root) > 0);
    TEST_ASSERT(asprintf(&s_fx.system, "%s/system", s_fx.root) > 0);
    TEST_ASSERT(asprintf(&s_fx.temp, "%s/temp", s_fx.root) > 0);
    TEST_ASSERT(asprintf(&s_fx.results, "%s/runtime/results", s_fx.data) > 0);
    make_dir(s_fx.data);
    make_dir(s_fx.system);
    make_dir(s_fx.temp);
    s_mount_root = s_fx.data;
    s_fx.config = (claw_lua_runtime_config_t) {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 32768, .max_inline_result_bytes = 8192, .log_bytes = RUNTIME_LOG_BYTES,
        .result_storage_bytes = 32768, .result_ttl_seconds = RUNTIME_RESULT_TTL_S, .default_timeout_ms = 1000,
        .max_nested_depth = 4, .task_stack_bytes = 16384, .system_root = s_fx.system, .data_root = s_fx.data,
        .temp_root = s_fx.temp, .results_dir = s_fx.results,
    };
    atomic_store(&s_effects, 0);
    atomic_store(&s_cleanup_count, 0);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&s_fx.config, &s_fx.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fx.runtime, "json", claw_lua_json_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fx.runtime, "probe", probe_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_thread_register(s_fx.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fx.runtime, "time", time_open, NULL, NULL));
}

static claw_lua_runtime_handle_t fixture_start(void)
{
    fixture_create();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_cleanup(s_fx.runtime, probe_cleanup));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_fx.runtime));
    return s_fx.runtime;
}

static char *wait_job_by(claw_lua_runtime_handle_t runtime, claw_lua_job_selector_t kind, const char *key,
                         const claw_execution_context_t *context, claw_lua_job_status_t expected)
{
    for (unsigned i = 0; i < RUNTIME_WAIT_POLLS; ++i) {
        claw_lua_job_snapshot_t snapshot;
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_get(runtime, kind, key, context, &snapshot));
        if (claw_lua_job_status_terminal(snapshot.status)) {
            TEST_ASSERT_EQUAL_MESSAGE(expected, snapshot.status, snapshot.json);
            return snapshot.json;
        }
        claw_lua_runtime_snapshot_free(&snapshot);
        vTaskDelay(RUNTIME_POLL_TICKS);
    }
    TEST_FAIL_MESSAGE("job did not complete");
    return NULL;
}

static char *wait_job(claw_lua_runtime_handle_t runtime, const char *id, const claw_execution_context_t *context,
                      claw_lua_job_status_t expected)
{
    return wait_job_by(runtime, CLAW_LUA_JOB_BY_ID, id, context, expected);
}

static esp_err_t submit_when_free(claw_lua_runtime_handle_t runtime, const claw_lua_request_t *request,
                                  const claw_execution_context_t *context, claw_lua_job_id_t id)
{
    // A terminal snapshot is published before the finished worker returns its slot, so admission may briefly stay busy.
    esp_err_t err = CLAW_LUA_ERR_BUSY;
    for (unsigned i = 0; err == CLAW_LUA_ERR_BUSY && i < RUNTIME_WAIT_POLLS; ++i) {
        err = claw_lua_runtime_submit(runtime, request, context, id);
        if (err == CLAW_LUA_ERR_BUSY) {
            vTaskDelay(RUNTIME_POLL_TICKS);
        }
    }
    return err;
}

static char *submit_wait(claw_lua_runtime_handle_t runtime, const claw_lua_request_t *request,
                         const claw_execution_context_t *context, claw_lua_job_status_t expected)
{
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, request, context, id));
    return wait_job(runtime, id, context, expected);
}

static char *run(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *context, const char *code,
                 claw_lua_job_status_t expected)
{
    claw_lua_job_id_t id;
    char *owned = strdup(code);
    TEST_ASSERT_NOT_NULL(owned);
    claw_lua_request_t request = {.code = owned};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, context, id));
    memset(owned, 'x', strlen(owned)); // Submit must own its copy.
    free(owned);
    return wait_job(runtime, id, context, expected);
}

static void run_expect(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *context, const char *code,
                       claw_lua_job_status_t expected, const char *needle)
{
    char *json = run(runtime, context, code, expected);
    if (needle) {
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, needle), json);
    }
    free(json);
}

static void run_captured(claw_lua_runtime_handle_t runtime, const claw_lua_request_t *request, claw_lua_job_status_t expected,
                         const char *needle)
{
    char *json = submit_wait(runtime, request, &s_context, expected);
    bool found = strstr(json, needle) != NULL;
    TEST_ASSERT_TRUE_MESSAGE(found, json);
    free(json);
}

static char *tail(claw_lua_runtime_handle_t runtime, const char *id, uint64_t since, size_t bytes)
{
    char *text = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_tail(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, since, bytes, &text));
    return text;
}

typedef struct {
    claw_lua_runtime_handle_t runtime;
    atomic_uint count;
    claw_lua_job_status_t expected;
    char *json;
} completion_probe_t;

// Runs in the job worker, so it uses assert() rather than Unity assertions.
static void completed(const char *id, claw_lua_job_status_t status, void *ctx)
{
    completion_probe_t *probe = ctx;
    assert(status == probe->expected);
    assert(atomic_load(&s_cleanup_count) > 0); // VM cleanup precedes completion.
    claw_lua_job_snapshot_t snapshot;
    assert(claw_lua_runtime_get(probe->runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, &snapshot) == ESP_OK);
    assert(snapshot.status == status);
    probe->json = snapshot.json; // Snapshot has its own native allocation.
    claw_lua_job_id_t replacement_id;
    const claw_lua_request_t replacement = {.code = "return true", .exclusive = "completion-probe", .replace = true};
    // The completed record stays active/pinned during callbacks; replacement must not reopen it.
    assert(claw_lua_runtime_submit(probe->runtime, &replacement, &s_context, replacement_id) == CLAW_LUA_ERR_BUSY);
    assert(claw_lua_runtime_get(probe->runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, &snapshot) == ESP_OK);
    assert(snapshot.status == status);
    claw_lua_runtime_snapshot_free(&snapshot);
    atomic_fetch_add(&probe->count, 1);
}

TEST_CASE("runtime completion callbacks observe pinned terminal records", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lua_runtime_register_module(runtime, "late", probe_open, NULL, NULL));
    static completion_probe_t probe;
    memset(&probe, 0, sizeof(probe));
    probe.runtime = runtime;
    static const struct {
        const char *code;
        claw_lua_job_status_t status;
    } cases[] = {
        {"return false", CLAW_LUA_JOB_DONE}, {"error('failed')", CLAW_LUA_JOB_FAILED},
        {"while true do end", CLAW_LUA_JOB_TIMEOUT}, {"while true do end", CLAW_LUA_JOB_STOPPED},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        probe.expected = cases[i].status;
        claw_lua_request_t request = {.code = cases[i].code, .timeout_set = true, .timeout_ms = 30, .on_complete = completed,
                                      .completion_ctx = &probe, .exclusive = "completion-probe"
                                     };
        claw_lua_job_id_t id;
        esp_err_t submitted = CLAW_LUA_ERR_BUSY;
        for (unsigned n = 0; n < RUNTIME_WAIT_POLLS && submitted == CLAW_LUA_ERR_BUSY; ++n) {
            submitted = claw_lua_runtime_submit(runtime, &request, &s_context, id);
            if (submitted == CLAW_LUA_ERR_BUSY) {
                vTaskDelay(RUNTIME_POLL_TICKS);
            }
        }
        TEST_ASSERT_EQUAL(ESP_OK, submitted);
        if (cases[i].status == CLAW_LUA_JOB_STOPPED) {
            TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
        }
        for (unsigned n = 0; n < RUNTIME_WAIT_POLLS && atomic_load(&probe.count) <= i; n++) {
            vTaskDelay(RUNTIME_POLL_TICKS);
        }
        TEST_ASSERT_EQUAL(i + 1, atomic_load(&probe.count));
        TEST_ASSERT_TRUE(probe.json && strstr(probe.json, id));
        free(probe.json);
        probe.json = NULL;
    }
    claw_lua_request_t rejected = {.code = "return true", .path = "/system/a.lua", .on_complete = completed, .completion_ctx = &probe};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_lua_runtime_submit(runtime, &rejected, &s_context, id));
    rejected.path = NULL;
    atomic_store(&s_fail_next_task, true);
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, claw_lua_runtime_submit(runtime, &rejected, &s_context, id));
    TEST_ASSERT_EQUAL(4, atomic_load(&probe.count));
}

TEST_CASE("runtime maps return values, errors, children and exits to job results", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    run_expect(runtime, &s_context, "local t=require('thread'); assert(not pcall(t.start,'/system/a.lua',{}, {name=12}));"
               "assert(not pcall(t.start,'/system/a.lua',{}, {name='a\\0b'})); return true", CLAW_LUA_JOB_DONE, NULL);
    char *json = run(runtime, &s_context, "return {value=16777217, text='a\\0b', empty=require('json').array({})}", CLAW_LUA_JOB_DONE);
    TEST_ASSERT_TRUE(strstr(json, "\"value\":16777217") && strstr(json, "a\\u0000b") && strstr(json, "\"empty\":[]"));
    free(json);
    run_expect(runtime, &s_context,
               "local j = require('json'); "
               "assert(tostring(j.decode('{\"a\":1}')) == '{\"a\":1}'); "
               "assert(tostring(j.array({1,2})) == '[1,2]'); "
               "local big = tostring(j.object({text = string.rep('中', 400)})); "
               "assert(#big <= 1027 and big:sub(-3) == '...'); "
               "local mutated = j.object({}); mutated.f = function() end; "
               "assert(tostring(mutated):match('^claw%.json%.object: ')); return true",
               CLAW_LUA_JOB_DONE, "\"value\":true");
    run_expect(runtime, &s_router,
               "local r, err = require('probe').risky(); assert(r == nil and tostring(err) == 'approval_denied: probe.risky'); error('checked:' .. tostring(err))",
               CLAW_LUA_JOB_FAILED, "checked:approval_denied: probe.risky");
    json = run(runtime, &s_context, "return nil, {code='offline',message='search unavailable'}", CLAW_LUA_JOB_FAILED);
    cJSON *business = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(business);
    TEST_ASSERT_EQUAL_STRING("offline", cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(business, "error"), "code")));
    cJSON_Delete(business);
    free(json);
    run_expect(runtime, &s_context, "return false", CLAW_LUA_JOB_DONE, "\"value\":false");
    run_expect(runtime, &s_context, "return nil, 'offline'", CLAW_LUA_JOB_FAILED, "module_error");
    run_expect(runtime, &s_context, "return nil, {unexpected=true}", CLAW_LUA_JOB_FAILED, "invalid_return");
    run_expect(runtime, &s_context, "return 1,2,3", CLAW_LUA_JOB_FAILED, "invalid_return");
    run_expect(runtime, &s_context, "error('script failure')", CLAW_LUA_JOB_FAILED, NULL);
    run_expect(runtime, &s_context, "error(setmetatable({}, {__tostring=function() return 'custom failure' end}))",
               CLAW_LUA_JOB_FAILED, "custom failure");
    run_expect(runtime, &s_context, "error({})", CLAW_LUA_JOB_FAILED, "(error object is a table value)");
    run_expect(runtime, &s_context, "assert(nil, {code='busy', message='all slots in use'})", CLAW_LUA_JOB_FAILED,
               "busy: all slots in use");
    run_expect(runtime, &s_context, "error({message='no code'})", CLAW_LUA_JOB_FAILED, "\"message\":\"no code\\n");
    run_expect(runtime, &s_context, "return json.null", CLAW_LUA_JOB_FAILED,
               "global 'json' is nil; modules are not globals, load it with local json = require('json')");
    run_expect(runtime, &s_context, "cache = cache or {hit=true}; return undefined_name == nil and cache.hit", CLAW_LUA_JOB_DONE,
               "\"value\":true");
    run_expect(runtime, &s_context, "return require('probe').child(\"return string.rep('x',9000)\").value:len()",
               CLAW_LUA_JOB_DONE, "\"value\":9000");
    run_expect(runtime, &s_context, "return require('probe').child([[return require('probe').child('return true').value]]).value",
               CLAW_LUA_JOB_DONE, "\"value\":true");
    // os.exit ends the job; pcall and coroutines only postpone it.
    run_expect(runtime, &s_context, "pcall(os.exit, true); while true do end", CLAW_LUA_JOB_DONE, "\"value\":null");
    run_expect(runtime, &s_context, "coroutine.resume(coroutine.create(os.exit), 3); while true do end", CLAW_LUA_JOB_FAILED,
               "exited with status 3");
    run_expect(runtime, &s_context, "os.exit(false)", CLAW_LUA_JOB_FAILED, "exited with status 1");
    run_expect(runtime, &s_context, "x = setmetatable({}, {__gc = function() os.exit(7) end}); return true", CLAW_LUA_JOB_FAILED,
               "exited with status 7");
    // A synchronous child is its own script: its exit status reaches the parent as the child's result.
    run_expect(runtime, &s_context, "local p=require('probe'); local ok=p.child('os.exit(true)'); local bad=p.child('os.exit(5)'); "
               "assert(ok.ok and not bad.ok and bad.error.message=='script exited with status 5'); return 'parent alive'",
               CLAW_LUA_JOB_DONE, "parent alive");
    run_expect(runtime, &s_context, "local ok,tb=xpcall(function() error('boom') end, debug.traceback); "
               "assert(not ok and tb:find('boom',1,true) and tb:find('stack traceback',1,true)); local t={}; "
               "assert(debug.traceback(t)==t and debug.traceback():find('stack traceback',1,true)); return true",
               CLAW_LUA_JOB_DONE, NULL);
    json = run(runtime, &s_context, "local function inner() error('nested failure') end; local function outer() inner(); return 1 end; local result=outer(); return result", CLAW_LUA_JOB_FAILED);
    bool traceback_ok = strstr(json, "stack traceback:") && strstr(json, "inner") && strstr(json, "outer") && strstr(json, "\"traceback\"");
    free(json);
    TEST_ASSERT_TRUE(traceback_ok);
    json = run(runtime, &s_context, "error(string.rep('错',1000))", CLAW_LUA_JOB_FAILED);
    cJSON *truncated = cJSON_Parse(json);
    free(json);
    TEST_ASSERT_NOT_NULL(truncated);
    bool is_truncated = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(truncated, "error"), "traceback_truncated"));
    cJSON_Delete(truncated);
    TEST_ASSERT_TRUE(is_truncated);
}

typedef struct {
    atomic_uint polls;
    atomic_bool withdrawn;
    bool expire;
    bool hold;
} approval_probe_t;

static esp_err_t approval_poll(const char *api, const char *args, void *ctx)
{
    approval_probe_t *probe = ctx;
    if (!api) {
        atomic_store(&probe->withdrawn, true);
        return ESP_OK;
    }
    assert(!strcmp(api, "probe.risky") && !strcmp(args, "{\"target\":\"device\"}"));
    unsigned poll = atomic_fetch_add(&probe->polls, 1);
    if (probe->expire) {
        atomic_fetch_add(&s_time_offset_us, INT64_C(61) * 1000000);
    }
    if (probe->hold || !poll) {
        return ESP_ERR_NOT_FINISHED;
    }
    return poll == 1 ? ESP_OK : ESP_FAIL;
}

TEST_CASE("approval policy belongs to the host and cannot be elevated by a child or callback", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    approval_probe_t probe = {0};
    claw_lua_request_t request = {.code = "return require('probe').risky()", .on_approval = approval_poll, .completion_ctx = &probe};
    claw_execution_context_t service = {.source = CLAW_EXECUTION_SERVICE, .principal = "service"};
    free(submit_wait(runtime, &request, &service, CLAW_LUA_JOB_FAILED));
    service.approval_policy = CLAW_APPROVAL_ALLOW;
    free(submit_wait(runtime, &request, &service, CLAW_LUA_JOB_DONE));
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.polls));

    request.code = "return require('probe').start([[return require('probe').risky()]],'detached')";
    free(submit_wait(runtime, &request, &s_context, CLAW_LUA_JOB_DONE));
    char *json = wait_job_by(runtime, CLAW_LUA_JOB_BY_NAME, "detached", &s_context, CLAW_LUA_JOB_FAILED);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, "approval_denied"), json);
    free(json);
    json = NULL;
    TEST_ASSERT_EQUAL(0, atomic_load(&probe.polls));
    request.code = "return require('probe').start([[return require('probe').risky()]],'trusted')";
    free(submit_wait(runtime, &request, &service, CLAW_LUA_JOB_DONE));
    free(wait_job_by(runtime, CLAW_LUA_JOB_BY_NAME, "trusted", &service, CLAW_LUA_JOB_DONE));
}

TEST_CASE("approval pauses the original VM, binds one operation and propagates nested denials", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    const char *risky = "return require('probe').risky()";
    run_expect(runtime, &s_router, risky, CLAW_LUA_JOB_FAILED, "approval_denied");
    run_expect(runtime, &s_context, risky, CLAW_LUA_JOB_FAILED, "approval_unavailable");
    run_expect(runtime, &s_context, "require('probe').risky(); os.exit(0)", CLAW_LUA_JOB_FAILED, "approval_unavailable");
    const claw_execution_context_t console = {.source = CLAW_EXECUTION_CONSOLE, .approval_policy = CLAW_APPROVAL_ALLOW, .principal = "console"};
    run_expect(runtime, &console, risky, CLAW_LUA_JOB_DONE, "\"value\":true");
    approval_probe_t probe = {0};
    claw_lua_request_t request = {
        .code = "local p=require('probe'); p.effect(); assert(p.child([[return require('probe').risky()]]).value); return true",
        .on_approval = approval_poll, .completion_ctx = &probe, .timeout_set = true, .timeout_ms = 40,
    };
    run_captured(runtime, &request, CLAW_LUA_JOB_DONE, "\"value\":true");
    TEST_ASSERT_EQUAL(1, atomic_load(&s_effects));
    TEST_ASSERT_EQUAL(2, atomic_load(&probe.polls));
    atomic_store(&probe.polls, 0);
    request.code = "local p=require('probe'); assert(p.risky()); p.child([[require('probe').risky()]]); return true";
    run_captured(runtime, &request, CLAW_LUA_JOB_FAILED, "approval_denied");
    TEST_ASSERT_EQUAL(3, atomic_load(&probe.polls));
}

TEST_CASE("approval withdraws pending requests on cancellation and timeout", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    approval_probe_t probe = {.hold = true};
    claw_lua_request_t request = {.code = "return require('probe').risky()", .on_approval = approval_poll, .completion_ctx = &probe};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
    for (unsigned i = 0; !atomic_load(&probe.polls) && i < RUNTIME_WAIT_POLLS; ++i) {
        vTaskDelay(RUNTIME_POLL_TICKS);
    }
    TEST_ASSERT_TRUE(atomic_load(&probe.polls));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_STOPPED));
    TEST_ASSERT_TRUE(atomic_load(&probe.withdrawn));
    atomic_store(&probe.withdrawn, false);
    probe.expire = true;
    run_captured(runtime, &request, CLAW_LUA_JOB_FAILED, "approval_timeout");
    TEST_ASSERT_TRUE(atomic_load(&probe.withdrawn));
}

TEST_CASE("runtime job logs keep binary output, warnings and the newest bytes", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    claw_lua_job_id_t id;
    const claw_lua_request_t binary_log = {.code = "print('a\\0b'); print('\\255'); return true"};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &binary_log, &s_context, id));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_DONE));
    char *text = tail(runtime, id, 0, 4);
    TEST_ASSERT_TRUE(strstr(text, "a\\u0000b") && strstr(text, "\"log_encoding\":\"utf-8\""));
    free(text);
    text = tail(runtime, id, 4, 4);
    TEST_ASSERT_NOT_NULL(strstr(text, "\"log_encoding\":\"base64\""));
    free(text);

    // Lua 5.5 warnings are on by default, honor @off/@on, and surface finalizer errors.
    const claw_lua_request_t warn_log = {
        .code = "warn('a','b'); warn('@off'); warn('hidden'); warn('@on'); "
        "setmetatable({}, {__gc=function() error('gc boom') end}); collectgarbage(); return true"
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &warn_log, &s_context, id));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_DONE));
    text = tail(runtime, id, 0, RUNTIME_LOG_BYTES);
    TEST_ASSERT_TRUE(strstr(text, "Lua warning: ab\\n") && !strstr(text, "hidden"));
    TEST_ASSERT_TRUE(strstr(text, "Lua warning: error in __gc (") && strstr(text, "gc boom)\\n"));
    free(text);

    // A write that straddles the ring end keeps exactly the newest log_bytes bytes.
    const claw_lua_request_t wrap_log = {.code = "print(string.rep('a',200)); print(string.rep('b',100)); return true"};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &wrap_log, &s_context, id));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_DONE));
    char expected[300] = "\"log\":\"";
    size_t used = strlen(expected);
    memset(expected + used, 'a', 154);
    used += 154;
    memcpy(expected + used, "\\n", 2);
    used += 2;
    memset(expected + used, 'b', 100);
    used += 100;
    memcpy(expected + used, "\\n\"", 4);
    text = tail(runtime, id, 0, RUNTIME_LOG_BYTES);
    TEST_ASSERT_TRUE(strstr(text, expected) && strstr(text, "\"log_truncated\":true"));
    free(text);

    // Only requests with capture_output report output; it keeps head and tail and marks the cut.
    text = run(runtime, &s_context, "print('hello'); return true", CLAW_LUA_JOB_DONE);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "\"output\""), text);
    free(text);
    // Native diagnostics stay in the job log only.
    claw_lua_request_t captured = {.code = "require('probe').diagnostic('noise'); print('hello'); return true", .capture_output = true};
    run_captured(runtime, &captured, CLAW_LUA_JOB_DONE, "\"output\":\"hello\\n\"");
    captured.code = "print('before'); error('failed after output')";
    run_captured(runtime, &captured, CLAW_LUA_JOB_FAILED, "\"output\":\"before\\n\"");
    captured.code = "print('\\255'); return true";
    run_captured(runtime, &captured, CLAW_LUA_JOB_DONE, "\"output\":\"?\\n\"");
    captured.code = "print(string.rep('a',200)); print(string.rep('b',200)); return true";
    const int printed = 2 * (200 + 1);
    char cut[RUNTIME_LOG_BYTES + 64] = "\"output\":\"";
    used = strlen(cut);
    memset(cut + used, 'a', RUNTIME_LOG_BYTES / 2);
    used += RUNTIME_LOG_BYTES / 2;
    used += sprintf(cut + used, "\\n[... %d bytes omitted ...]\\n", printed - RUNTIME_LOG_BYTES);
    memset(cut + used, 'b', RUNTIME_LOG_BYTES / 2 - 1);
    used += RUNTIME_LOG_BYTES / 2 - 1;
    memcpy(cut + used, "\\n\"", 4);
    run_captured(runtime, &captured, CLAW_LUA_JOB_DONE, cut);
}

TEST_CASE("runtime large results outlive job eviction, stay scoped and expire", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    claw_lua_job_id_t id;
    const claw_lua_request_t request = {.code = "print(string.rep('log',2000)); return string.rep('x',9000)"};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
    char *json = wait_job(runtime, id, &s_context, CLAW_LUA_JOB_DONE);
    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_TRUE(root && cJSON_IsTrue(cJSON_GetObjectItem(root, "log_truncated")));
    const cJSON *reference = cJSON_GetObjectItem(root, "result_ref");
    TEST_ASSERT_NOT_NULL(reference);
    char *result_path = strdup(cJSON_GetStringValue(cJSON_GetObjectItem(reference, "path")));
    TEST_ASSERT_NOT_NULL(result_path);
    cJSON_Delete(root);
    free(json);
    FILE *file = fopen(result_path, "rb");
    TEST_ASSERT_TRUE(file && !fseek(file, 0, SEEK_END) && ftell(file) == 9002);
    fclose(file);
    char *protect_code = NULL;
    TEST_ASSERT(asprintf(&protect_code,
                         "local r=[=[%s]=]; local u=[=[%s/runtime/RESULTS]=]; local d=[=[%s/runtime/results.]=]; "
                         "assert(not io.open(r..'/owned.json','w')); assert(not io.open(u..'/owned.json','w')); "
                         "assert(not io.open(d..'/owned.json','w')); assert(not os.rename(r, r..'_renamed')); return true",
                         s_fx.results, s_fx.data, s_fx.data) > 0);
    run_expect(runtime, &s_context, protect_code, CLAW_LUA_JOB_DONE, NULL);
    free(protect_code);
    char *text = tail(runtime, id, 0, 64);
    TEST_ASSERT_NOT_NULL(strstr(text, "\"log_truncated\":true"));
    free(text);
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_lua_runtime_get(runtime, CLAW_LUA_JOB_BY_ID, id, &s_other, &snapshot));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_other, NULL));

    for (unsigned i = 0; i < 12; ++i) {
        run_expect(runtime, &s_context, "return true", CLAW_LUA_JOB_DONE, NULL);
    }
    TEST_ASSERT_EQUAL_MESSAGE(0, access(result_path, R_OK), "job eviction must not delete the result");
    run_expect(runtime, &s_context, "require('probe').effect(); return string.rep('y',30000)", CLAW_LUA_JOB_FAILED,
               "result_delivery_failed");
    TEST_ASSERT_EQUAL(1, atomic_load(&s_effects));
    atomic_fetch_add(&s_time_offset_us, (int64_t)(RUNTIME_RESULT_TTL_S + 1) * 1000000);
    run_expect(runtime, &s_context, "return string.rep('y',30000)", CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_NOT_EQUAL(0, access(result_path, F_OK));
    free(result_path);
}

TEST_CASE("scoped job selection distinguishes names from IDs across history eviction", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    claw_lua_job_id_t first, second;
    const claw_lua_request_t initial = {.code = "return 1", .name = "first"};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &initial, &s_context, first));
    free(wait_job(runtime, first, &s_context, CLAW_LUA_JOB_DONE));
    const claw_lua_request_t named = {
        .code = "while true do require('probe').block() end", .name = first, .timeout_set = true
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &named, &s_context, second));
    claw_lua_job_state_t state;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_job_state(runtime, CLAW_LUA_JOB_BY_ID, first, &s_context, &state));
    TEST_ASSERT_EQUAL_STRING(first, state.job_id);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, state.status);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_lua_runtime_job_state(runtime, CLAW_LUA_JOB_BY_NAME, first, &s_other, &state));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_job_state(runtime, CLAW_LUA_JOB_BY_NAME, first, &s_context, &state));
    TEST_ASSERT_EQUAL_STRING(second, state.job_id);

    for (size_t i = 0; i < s_fx.config.max_jobs; ++i) {
        free(run(runtime, &s_context, "return true", CLAW_LUA_JOB_DONE));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, first, &s_context, NULL));
    claw_lua_job_snapshot_t snap;
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, first, &s_context, 1, &snap));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_job_state(runtime, CLAW_LUA_JOB_BY_NAME, first, &s_context, &state));
    TEST_ASSERT_EQUAL_STRING(second, state.job_id);
    TEST_ASSERT_TRUE(state.status == CLAW_LUA_JOB_QUEUED || state.status == CLAW_LUA_JOB_RUNNING);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, second, &s_context, NULL));
    free(wait_job(runtime, second, &s_context, CLAW_LUA_JOB_STOPPED));
}

TEST_CASE("runtime reserves a router slot and bounds concurrent jobs", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    claw_lua_job_id_t ids[RUNTIME_ROUTER_JOBS], extra, rejected_id, alive_id;
    // Sleeping holders keep their slots without starving same-priority workers on SMP targets.
    const claw_lua_request_t request = {.code = "while true do require('probe').block() end", .timeout_ms = 10000, .timeout_set = true};
    const claw_lua_request_t alive = {.code = "return 'control alive'"};
    // A router job uses its reserved slot, then borrows ordinary capacity.
    // Mixed traffic must still stay within max_concurrent + one reserved slot.
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, extra));
    for (unsigned i = 0; i < RUNTIME_ROUTER_JOBS; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_router, ids[i]));
    }
    TEST_ASSERT_EQUAL(CLAW_LUA_ERR_BUSY, claw_lua_runtime_submit(runtime, &request, &s_router, rejected_id));
    TEST_ASSERT_EQUAL(CLAW_LUA_ERR_BUSY, claw_lua_runtime_submit(runtime, &request, &s_context, rejected_id));
    for (unsigned i = 0; i < RUNTIME_ROUTER_JOBS; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, ids[i], &s_router, NULL));
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, extra, &s_context, NULL));
    for (unsigned i = 0; i < RUNTIME_ROUTER_JOBS; ++i) {
        free(wait_job(runtime, ids[i], &s_router, CLAW_LUA_JOB_STOPPED));
    }
    free(wait_job(runtime, extra, &s_context, CLAW_LUA_JOB_STOPPED));
    for (unsigned i = 0; i < RUNTIME_ROUTER_JOBS; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, submit_when_free(runtime, &request, &s_context, ids[i]));
    }
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, extra));
    TEST_ASSERT_EQUAL(ESP_OK, submit_when_free(runtime, &alive, &s_router, alive_id));
    free(wait_job(runtime, alive_id, &s_router, CLAW_LUA_JOB_DONE));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lua_runtime_delete(runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel_all(runtime, NULL, &s_context));
    for (unsigned i = 0; i < RUNTIME_ROUTER_JOBS; ++i) {
        free(wait_job(runtime, ids[i], &s_context, CLAW_LUA_JOB_STOPPED));
    }
}

TEST_CASE("runtime enforces timeouts, cancellation and descendant budgets", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    claw_lua_job_id_t id;
    claw_lua_request_t request = {.code = "require('probe').block(); return 1", .timeout_ms = 10, .timeout_set = true};
    free(submit_wait(runtime, &request, &s_context, CLAW_LUA_JOB_TIMEOUT));
    request = (claw_lua_request_t) {
        .code = "while true do end", .timeout_ms = 0, .timeout_set = true
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_STOPPED));
    // A module boundary raises the same reason as the hook, even inside script pcall.
    request = (claw_lua_request_t) {
        .code = "require('time').sleep_ms(5000)", .timeout_ms = 20, .timeout_set = true
    };
    char *interrupted = submit_wait(runtime, &request, &s_context, CLAW_LUA_JOB_TIMEOUT);
    TEST_ASSERT_NOT_NULL(strstr(interrupted, "execution deadline exceeded"));
    TEST_ASSERT_NOT_NULL(strstr(interrupted, "stack traceback:"));
    free(interrupted);
    for (unsigned protected = 0; protected < 2; ++protected) {
        atomic_store(&s_waiting, false);
        unsigned cleaned = atomic_load(&s_cleanup_count);
        request = (claw_lua_request_t) {
            .code = protected ? "pcall(require('time').sleep_ms,5000); return true" : "require('time').sleep_ms(5000)",
            .timeout_ms = 0, .timeout_set = true
        };
        TEST_ASSERT_EQUAL(ESP_OK, submit_when_free(runtime, &request, &s_context, id));
        for (unsigned i = 0; i < RUNTIME_WAIT_POLLS && !atomic_load(&s_waiting); ++i) {
            vTaskDelay(RUNTIME_POLL_TICKS);
        }
        TEST_ASSERT_TRUE(atomic_load(&s_waiting));
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
        interrupted = wait_job(runtime, id, &s_context, CLAW_LUA_JOB_STOPPED);
        TEST_ASSERT_NOT_NULL(strstr(interrupted, "execution cancelled"));
        TEST_ASSERT_NULL(strstr(interrupted, "module cleanup failed"));
        TEST_ASSERT_GREATER_THAN(cleaned, atomic_load(&s_cleanup_count));
        free(interrupted);
    }
    run_expect(runtime, &s_context, "require('probe').stop_after(function() os.exit(0) end)", CLAW_LUA_JOB_STOPPED, "execution cancelled");
    run_expect(runtime, &s_context, "require('probe').stop_after(function() os.exit(1) end)", CLAW_LUA_JOB_STOPPED, "execution cancelled");
    run_expect(runtime, &s_context, "return require('probe').child([[require('probe').stop_after(function() os.exit(0) end)]])",
               CLAW_LUA_JOB_STOPPED, "execution cancelled");
    run_expect(runtime, &s_context, "return string.rep('z',2000000)", CLAW_LUA_JOB_FAILED, NULL);
    // Buffered string building has no emergency collection, so garbage must be reclaimed before the budget runs out.
    run_expect(runtime, &s_context, "local keep=string.rep('k',200000); local parts={}; for i=1,600 do parts[i]=string.rep('p',100) end; "
               "for _=1,40 do assert(#table.concat(parts)==60000) end; return #keep", CLAW_LUA_JOB_DONE, NULL);
    // Detached descendants inherit deadline and allocation budget even after the parent exits.
    request = (claw_lua_request_t) {
        .code = "return require('probe').start('while true do end','deadline-child')", .timeout_set = true, .timeout_ms = 30
    };
    free(submit_wait(runtime, &request, &s_context, CLAW_LUA_JOB_DONE));
    free(wait_job_by(runtime, CLAW_LUA_JOB_BY_NAME, "deadline-child", &s_context, CLAW_LUA_JOB_TIMEOUT));
    request = (claw_lua_request_t) {
        .code = "require('probe').start('while true do end','cancel-child'); while true do end", .timeout_set = true, .timeout_ms = 0
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
    claw_lua_job_snapshot_t snapshot;
    for (unsigned i = 0; i < RUNTIME_WAIT_POLLS; ++i) {
        if (claw_lua_runtime_get(runtime, CLAW_LUA_JOB_BY_NAME, "cancel-child", &s_context, &snapshot) == ESP_OK) {
            claw_lua_runtime_snapshot_free(&snapshot);
            break;
        }
        vTaskDelay(RUNTIME_POLL_TICKS);
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, NULL));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_STOPPED));
    free(wait_job_by(runtime, CLAW_LUA_JOB_BY_NAME, "cancel-child", &s_context, CLAW_LUA_JOB_STOPPED));
    run_expect(runtime, &s_context, "local p=require('probe'); local id=p.start('while true do end'); p.cancel(id); p.block(); "
               "return 'parent alive'", CLAW_LUA_JOB_DONE, "parent alive");
    run_expect(runtime, &s_context, "local keep=string.rep('x',350000); require('probe').start([[return string.rep('y',350000)]],"
               "'budget-child'); require('probe').block(); return #keep", CLAW_LUA_JOB_DONE, NULL);
    char *json = wait_job_by(runtime, CLAW_LUA_JOB_BY_NAME, "budget-child", &s_context, CLAW_LUA_JOB_FAILED);
    TEST_ASSERT_NOT_NULL(strstr(json, "memory"));
    free(json);
}

TEST_CASE("runtime native allocations pace the collector", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    atomic_store(&s_native_live, 0);
    atomic_store(&s_native_peak, 0);
    char *code = NULL;
    TEST_ASSERT(asprintf(&code, "local p=require('probe'); for _=1,%d do local _, aligned=p.native(); assert(aligned) end; "
                         "return true", RUNTIME_NATIVE_BLOCKS) > 0);
    run_expect(runtime, &s_context, code, CLAW_LUA_JOB_DONE, NULL);
    free(code);
    TEST_ASSERT_LESS_THAN(RUNTIME_NATIVE_PEAK_MAX, atomic_load(&s_native_peak));
    TEST_ASSERT_EQUAL(0, atomic_load(&s_native_live));
}

TEST_CASE("runtime file jobs see the reviewed standard library surface", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    static const char *const files[][2] = {
        {"mod.lua", "return (... or 0) + 1"}, {"env.lua", "return value"}, {"bin.lua", "\x1bLua"},
        {"helper.lua", "return 'helper'"}, {"pkg/init.lua", "return 'init'"},
    };
    char *dir = NULL, *path = NULL, *outside = NULL, *args = NULL;
    TEST_ASSERT(asprintf(&dir, "%s/environment", s_fx.data) > 0);
    make_dir(dir);
    TEST_ASSERT(asprintf(&path, "%s/pkg", dir) > 0);
    make_dir(path);
    free(path);
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        TEST_ASSERT(asprintf(&path, "%s/%s", dir, files[i][0]) > 0);
        write_file(path, files[i][1], strlen(files[i][1]));
        free(path);
    }
    TEST_ASSERT(asprintf(&outside, "%s/outside.lua", s_fx.root) > 0);
    write_file(outside, "return 1", strlen("return 1"));
    TEST_ASSERT(asprintf(&path, "%s/main.lua", dir) > 0);
    size_t length = (size_t)(environment_lua_end - environment_lua_start);
    write_file(path, environment_lua_start, length && !environment_lua_start[length - 1] ? length - 1 : length);
    TEST_ASSERT(asprintf(&args, "{\"outside\":\"%s\",\"system\":\"%s\",\"root\":\"%s\"}", outside, s_fx.system, s_fx.root) > 0);
    claw_lua_job_id_t id;
    const claw_lua_request_t request = {
        .path = path, .args_json = args, .timeout_ms = RUNTIME_FILE_JOB_TIMEOUT_MS, .timeout_set = true
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &s_context, id));
    free(wait_job(runtime, id, &s_context, CLAW_LUA_JOB_DONE));
    const claw_lua_request_t bad_args_request = {
        .code = "return true", .args_json = "\"not_an_object\"", .timeout_ms = RUNTIME_FILE_JOB_TIMEOUT_MS, .timeout_set = true
    };
    char *bad_args_result = submit_wait(runtime, &bad_args_request, &s_context, CLAW_LUA_JOB_FAILED);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(bad_args_result, "args must decode to a JSON object/table"), bad_args_result);
    free(bad_args_result);
    bad_args_result = NULL;
    // A script replacing the file finalizer must not keep runtime slots after its job ends.
    char *leak = NULL;
    TEST_ASSERT(asprintf(&leak, "local mt=getmetatable(io.stdout); mt.__gc=function() end; mt.__close=mt.__gc; "
                         "for _=1,4 do assert(io.open('%s/mod.lua')) end; return true", dir) > 0);
    run_expect(runtime, &s_context, leak, CLAW_LUA_JOB_DONE, NULL);
    run_expect(runtime, &s_context, leak, CLAW_LUA_JOB_DONE, NULL);
    free(leak);
    // print flushes pending io.write output first; stderr shares the job log.
    char *text = tail(runtime, id, 0, RUNTIME_LOG_BYTES);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "wp\\ne\\n"), text);
    free(text);
    free(dir);
    free(path);
    free(outside);
    free(args);
}

TEST_CASE("runtime IPC endpoints and sync objects are scoped to their owner", "[runtime]")
{
    claw_lua_runtime_handle_t runtime = fixture_start();
    const claw_lua_request_t recipient = {
        .code = "local i=require('thread').ipc; assert(i.wait({'inbox'}).inbox); return i.self():recv()",
        .timeout_ms = 5000, .timeout_set = true
    };
    const claw_lua_ipc_config_t ipc = {.depth = 1, .item_bytes = 8};
    claw_lua_job_id_t recipient_id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_ipc_submit(runtime, &recipient, &s_context, &ipc, recipient_id, NULL));
    char *sender = NULL;
    TEST_ASSERT(asprintf(&sender, "local tx,e=require('thread').ipc.open('%s'); assert(not tx and e.code=='not_found'); return true",
                         recipient_id) > 0);
    run_expect(runtime, &s_other, sender, CLAW_LUA_JOB_DONE, NULL);
    claw_execution_context_t foreign = s_context;
    foreign.principal = "different principal";
    run_expect(runtime, &foreign, sender, CLAW_LUA_JOB_DONE, NULL);
    free(sender);
    TEST_ASSERT(asprintf(&sender, "return assert(require('thread').ipc.open('%s')):send('done')", recipient_id) > 0);
    run_expect(runtime, &s_context, sender, CLAW_LUA_JOB_DONE, NULL);
    free(sender);
    free(wait_job(runtime, recipient_id, &s_context, CLAW_LUA_JOB_DONE));
    run_expect(runtime, &s_context, "assert(require('thread').sync.queue_create('private')); return true", CLAW_LUA_JOB_DONE, NULL);
    run_expect(runtime, &s_other, "local q=require('thread').sync; local v,e=q.queue_recv('private',0); "
               "assert(v==nil and e=='not_found'); assert(q.queue_create('private')); return true", CLAW_LUA_JOB_DONE, NULL);
    // A lock held by a finished coroutine is released when its job exits.
    run_expect(runtime, &s_context, "local s=require('thread').sync; assert(s.lock_create('exit-lock')); "
               "assert(coroutine.resume(coroutine.create(function() assert(s.lock('exit-lock',0)) end))); return true",
               CLAW_LUA_JOB_DONE, NULL);
    run_expect(runtime, &s_context, "local s=require('thread').sync; assert(s.lock('exit-lock',100)); assert(s.unlock('exit-lock'));"
               "assert(s.lock_delete('exit-lock')); return true", CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("runtime reports a failing module cleanup as a job failure", "[runtime]")
{
    fixture_create();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_cleanup(s_fx.runtime, probe_failed_cleanup));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_fx.runtime));
    run_expect(s_fx.runtime, &s_context, "return true", CLAW_LUA_JOB_FAILED, "module cleanup failed");
}

TEST_CASE("runtime hw helpers validate options and default owner tags", "[runtime]")
{
    claw_hw_registry_handle_t hw_reg = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_create(&hw_reg));
    const claw_hw_resource_config_t res = { .resource = "gpio:4", .policy = CLAW_HW_EXCLUSIVE };
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_register(hw_reg, &res, 1));

    s_fx.root = (char *)claw_test_runner_root();
    s_saved_priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, RUNTIME_CONTROL_PRIORITY);
    TEST_ASSERT(asprintf(&s_fx.data, "%s/data", s_fx.root) > 0);
    TEST_ASSERT(asprintf(&s_fx.system, "%s/system", s_fx.root) > 0);
    TEST_ASSERT(asprintf(&s_fx.temp, "%s/temp", s_fx.root) > 0);
    TEST_ASSERT(asprintf(&s_fx.results, "%s/runtime/results", s_fx.data) > 0);
    make_dir(s_fx.data);
    make_dir(s_fx.system);
    make_dir(s_fx.temp);
    s_mount_root = s_fx.data;
    s_fx.config = (claw_lua_runtime_config_t) {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 32768, .max_inline_result_bytes = 8192, .log_bytes = RUNTIME_LOG_BYTES,
        .result_storage_bytes = 32768, .result_ttl_seconds = RUNTIME_RESULT_TTL_S, .default_timeout_ms = 1000,
        .max_nested_depth = 4, .task_stack_bytes = 16384, .system_root = s_fx.system, .data_root = s_fx.data,
        .temp_root = s_fx.temp, .results_dir = s_fx.results, .hw_registry = hw_reg,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&s_fx.config, &s_fx.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_fx.runtime, "probe", probe_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_fx.runtime));

    const char *code =
        "local p = require('probe')\n"
        "local f, r, c = p.hw_helpers({ flag = true, ratio = 0.25, count = 5 })\n"
        "assert(f == true and math.abs(r - 0.25) < 1e-5 and c == 5)\n"
        "local f2, r2, c2 = p.hw_helpers({})\n"
        "assert(f2 == false and math.abs(r2 - 0.5) < 1e-5 and c2 == 0)\n"
        "assert(not pcall(p.hw_helpers, { bogus = 1 }))\n"
        "assert(not pcall(p.hw_helpers, { [1] = true }))\n"
        "assert(not pcall(p.hw_helpers, { flag = 1 }))\n"
        "assert(not pcall(p.hw_helpers, { ratio = 0/0 }))\n"
        "assert(not pcall(p.hw_helpers, { ratio = math.huge }))\n"
        "local ok_ratio, err_ratio = pcall(p.hw_helpers, { ratio = 1.5 })\n"
        "assert(not ok_ratio and tostring(err_ratio):find('must be finite and between', 1, true))\n"
        "local ok_rng, err_rng = pcall(p.hw_helpers, { count = 11 })\n"
        "assert(not ok_rng and tostring(err_rng):find('probe.hw count out of range (1..10)', 1, true))\n"
        "local claim = p.hw_claim_default()\n"
        "assert(#claim.tag > 0 and claim.owner == claim.tag and claim.released)\n"
        "assert(claim.conflict ~= 0)\n"
        "return true";
    run_expect(s_fx.runtime, &s_context, code, CLAW_LUA_JOB_DONE, NULL);

    fixture_close();
    const char *unreg[] = { "gpio:4" };
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_unregister(hw_reg, unreg, 1));
    TEST_ASSERT_EQUAL(ESP_OK, claw_hw_registry_delete(hw_reg));
}
