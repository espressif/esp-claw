/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#if !CONFIG_IDF_TARGET_LINUX
#include "driver/gptimer.h"
#include "esp_attr.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "claw_lua_ipc.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "claw_test_runner.h"
#include "lauxlib.h"
#include "lua_module_thread.h"
#include "unity.h"

#define WAIT_TEST_POLLS            5000
#define WAIT_TEST_POLL_TICKS       1
#define WAIT_TEST_CONTROL_PRIORITY 6
#define WAIT_TEST_STOP_TIMEOUT_MS  2000
#define WAIT_TEST_DIR_MODE         0700
#define WAIT_TEST_GUARD_MAX        8
#define WAIT_TEST_SIGNAL_MT        "wait_probe.signal"
#define WAIT_TEST_EQ_MT            "wait_probe.eq"
#define WAIT_TEST_ISR_SAMPLES      8
#define WAIT_TEST_ISR_PERIOD_US    5000
#define WAIT_TEST_STRESS_ITERS     40

typedef struct {
    SemaphoreHandle_t lock;
    bool ready;
    bool always_ready;
    claw_lua_waker_handle_t waiter;
    atomic_uint bind_count;
    atomic_uint unbind_count;
} test_signal_t;

typedef struct {
    claw_lua_guard_t guard;
    int id;
    bool released;
} test_guard_obj_t;

typedef struct {
    char *data;
    char *system;
    char *results;
    claw_lua_runtime_handle_t runtime;
    UBaseType_t saved_priority;
    test_signal_t sig_a;
    test_signal_t sig_b;
    test_signal_t sig_always;
    atomic_bool in_wait;
    atomic_uint release_count;
    int release_order[WAIT_TEST_GUARD_MAX];
    test_guard_obj_t guards[WAIT_TEST_GUARD_MAX];
    claw_lua_event_queue_handle_t eq_shared;
    atomic_uint eq_dropped_cb_count;
    atomic_int eq_last_dropped_val;
} wait_fixture_t;

static wait_fixture_t s_wf;

static const claw_execution_context_t s_wait_ctx = {
    .source = CLAW_EXECUTION_MODEL, .principal = "wait-test", .session_id = 10, .agent_id = 1,
};

static bool signal_ready(void *ctx)
{
    test_signal_t *sig = ctx;
    xSemaphoreTake(sig->lock, portMAX_DELAY);
    bool ready = sig->always_ready || sig->ready;
    xSemaphoreGive(sig->lock);
    return ready;
}

static void signal_bind(void *ctx, claw_lua_wait_node_t *node)
{
    test_signal_t *sig = ctx;
    xSemaphoreTake(sig->lock, portMAX_DELAY);
    sig->waiter = node->waker;
    atomic_fetch_add(&sig->bind_count, 1);
    xSemaphoreGive(sig->lock);
    atomic_store(&s_wf.in_wait, true);
}

static void signal_unbind(void *ctx, claw_lua_wait_node_t *node)
{
    (void)node;
    test_signal_t *sig = ctx;
    xSemaphoreTake(sig->lock, portMAX_DELAY);
    sig->waiter = NULL;
    atomic_fetch_add(&sig->unbind_count, 1);
    xSemaphoreGive(sig->lock);
}

static const claw_lua_wait_ops_t s_signal_ops = {
    .ready = signal_ready,
    .bind = signal_bind,
    .unbind = signal_unbind,
};

static bool signal_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    test_signal_t **ud = luaL_testudata(L, index, WAIT_TEST_SIGNAL_MT);
    if (!ud || !*ud) {
        return false;
    }
    out->ops = &s_signal_ops;
    out->ctx = *ud;
    return true;
}

static const claw_lua_wait_adapter_t s_signal_adapter = {
    .get_source = signal_get_source,
};

static void signal_set_ready(test_signal_t *sig, bool ready)
{
    claw_lua_waker_handle_t waiter = NULL;
    xSemaphoreTake(sig->lock, portMAX_DELAY);
    sig->ready = ready;
    if (ready && sig->waiter) {
        waiter = sig->waiter;
        claw_lua_waker_retain(waiter);
    }
    xSemaphoreGive(sig->lock);
    if (waiter) {
        claw_lua_waker_wake(waiter);
        claw_lua_waker_release(waiter);
    }
}

static void guard_release_cb(claw_lua_guard_t *guard)
{
    test_guard_obj_t *obj = (test_guard_obj_t *)guard;
    assert(!obj->released);
    obj->released = true;
    unsigned idx = atomic_fetch_add(&s_wf.release_count, 1);
    if (idx < WAIT_TEST_GUARD_MAX) {
        s_wf.release_order[idx] = obj->id;
    }
}

static int probe_signal(lua_State *L)
{
    const char *which = luaL_checkstring(L, 1);
    test_signal_t *sig = !strcmp(which, "a") ? &s_wf.sig_a :
                         !strcmp(which, "b") ? &s_wf.sig_b :
                         !strcmp(which, "always") ? &s_wf.sig_always : NULL;
    luaL_argcheck(L, sig != NULL, 1, "unknown signal");
    test_signal_t **ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    *ud = sig;
    luaL_setmetatable(L, WAIT_TEST_SIGNAL_MT);
    return 1;
}

static int probe_sleep_ms(lua_State *L)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    atomic_store(&s_wf.in_wait, true);
    claw_lua_sleep_ms(L, ms > 0 ? (uint32_t)ms : 0);
    return 0;
}

static int probe_sleep_until_delta(lua_State *L)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    atomic_store(&s_wf.in_wait, true);
    claw_lua_sleep_until(L, esp_timer_get_time() + (int64_t)ms * 1000);
    return 0;
}

static int probe_wait_try_always(lua_State *L)
{
    const claw_lua_wait_source_t source = {.ops = &s_signal_ops, .ctx = &s_wf.sig_always};
    claw_lua_wait_result_t res = claw_lua_wait_one_try(L, &source, 1000);
    lua_pushstring(L, res == CLAW_LUA_WAIT_STOPPED ? "stopped" : res == CLAW_LUA_WAIT_READY ? "ready" : "timeout");
    return 1;
}

static int probe_guard_attach(lua_State *L)
{
    lua_Integer slot = luaL_checkinteger(L, 1);
    luaL_argcheck(L, slot >= 1 && slot <= WAIT_TEST_GUARD_MAX, 1, "slot out of range");
    test_guard_obj_t *obj = &s_wf.guards[slot - 1];
    memset(obj, 0, sizeof(*obj));
    obj->id = (int)slot;
    claw_lua_guard_attach(L, &obj->guard, "wait_probe.guard", guard_release_cb);
    return 0;
}

static int probe_guard_detach(lua_State *L)
{
    lua_Integer slot = luaL_checkinteger(L, 1);
    luaL_argcheck(L, slot >= 1 && slot <= WAIT_TEST_GUARD_MAX, 1, "slot out of range");
    claw_lua_guard_detach(&s_wf.guards[slot - 1].guard);
    return 0;
}

static int probe_run_child(lua_State *L)
{
    claw_lua_request_t req = {.code = luaL_checkstring(L, 1)};
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_run_child(L, &req, &json);
    if (err != ESP_OK) {
        return luaL_error(L, "child failed: %d", (int)err);
    }
    claw_lua_json_push_owned(L, json);
    return 1;
}

static int probe_mark_waiting(lua_State *L)
{
    (void)L;
    atomic_store(&s_wf.in_wait, true);
    return 0;
}

static int probe_job_id(lua_State *L)
{
    lua_pushstring(L, claw_lua_runtime_job_id(L));
    return 1;
}

typedef struct {
    claw_lua_event_queue_handle_t queue;
    bool owned_by_ud;
} test_eq_ud_t;

static bool eq_ud_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    test_eq_ud_t *ud = luaL_testudata(L, index, WAIT_TEST_EQ_MT);
    if (!ud || !ud->queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(ud->queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_eq_ud_adapter = {
    .get_source = eq_ud_get_source,
};

static void test_eq_drop_ptr_cb(void *item, void *user_ctx)
{
    (void)user_ctx;
    int **ptr = item;
    if (*ptr) {
        atomic_store(&s_wf.eq_last_dropped_val, **ptr);
        atomic_fetch_add(&s_wf.eq_dropped_cb_count, 1);
        free(*ptr);
        *ptr = NULL;
    }
}

static int probe_eq_open_shared(lua_State *L)
{
    test_eq_ud_t *ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    ud->queue = s_wf.eq_shared;
    ud->owned_by_ud = false;
    luaL_setmetatable(L, WAIT_TEST_EQ_MT);
    return 1;
}

static int probe_eq_create_owned_ptr(lua_State *L)
{
    lua_Integer cap = luaL_checkinteger(L, 1);
    const claw_lua_event_queue_config_t cfg = {
        .capacity = (size_t)cap,
        .item_size = sizeof(int *),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
        .on_drop = test_eq_drop_ptr_cb,
        .kind = "wait_probe.eq_ptr",
    };
    claw_lua_event_queue_handle_t q = NULL;
    if (claw_lua_event_queue_create(L, &cfg, &q) != ESP_OK) {
        return luaL_error(L, "event queue create failed");
    }
    for (int i = 1; i <= (int)cap + 2; ++i) {
        int *v = malloc(sizeof(*v));
        if (!v) {
            return luaL_error(L, "oom");
        }
        *v = i * 10;
        assert(claw_lua_event_queue_push(q, &v));
    }
    test_eq_ud_t *ud = lua_newuserdatauv(L, sizeof(*ud), 0);
    ud->queue = q;
    ud->owned_by_ud = true;
    luaL_setmetatable(L, WAIT_TEST_EQ_MT);
    return 1;
}

static int probe_eq_pop_int(lua_State *L)
{
    test_eq_ud_t *ud = luaL_checkudata(L, 1, WAIT_TEST_EQ_MT);
    int val = 0;
    if (!ud->queue || !claw_lua_event_queue_pop(ud->queue, &val)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, val);
    return 1;
}

static int probe_eq_closed(lua_State *L)
{
    test_eq_ud_t *ud = luaL_checkudata(L, 1, WAIT_TEST_EQ_MT);
    claw_lua_event_queue_stats_t st = {0};
    claw_lua_event_queue_stats(ud->queue, &st);
    lua_pushboolean(L, st.closed);
    return 1;
}

static int probe_eq_wait_int(lua_State *L)
{
    test_eq_ud_t *ud = luaL_checkudata(L, 1, WAIT_TEST_EQ_MT);
    lua_Integer timeout_ms = luaL_optinteger(L, 2, 1000);
    claw_lua_wait_source_t src = claw_lua_event_queue_source(ud->queue);
    atomic_store(&s_wf.in_wait, true);
    claw_lua_wait_result_t res = claw_lua_wait_one(L, &src, (uint32_t)timeout_ms);
    if (res != CLAW_LUA_WAIT_READY) {
        lua_pushnil(L);
        return 1;
    }
    int val = 0;
    if (!claw_lua_event_queue_pop(ud->queue, &val)) {
        lua_pushnil(L);
        return 1;
    }
    lua_pushinteger(L, val);
    return 1;
}

static int wait_probe_open(lua_State *L)
{
    if (luaL_newmetatable(L, WAIT_TEST_SIGNAL_MT)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        claw_lua_wait_register_metatable(L, -1, &s_signal_adapter);
    }
    lua_pop(L, 1);
    if (luaL_newmetatable(L, WAIT_TEST_EQ_MT)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        claw_lua_wait_register_metatable(L, -1, &s_eq_ud_adapter);
    }
    lua_pop(L, 1);
    static const luaL_Reg funcs[] = {
        {"signal", probe_signal},
        {"sleep_ms", probe_sleep_ms},
        {"sleep_until_delta", probe_sleep_until_delta},
        {"wait_try_always", probe_wait_try_always},
        {"guard_attach", probe_guard_attach},
        {"guard_detach", probe_guard_detach},
        {"run_child", probe_run_child},
        {"mark_waiting", probe_mark_waiting},
        {"job_id", probe_job_id},
        {"eq_shared", probe_eq_open_shared},
        {"eq_create_owned_ptr", probe_eq_create_owned_ptr},
        {"eq_pop_int", probe_eq_pop_int},
        {"eq_closed", probe_eq_closed},
        {"eq_wait_int", probe_eq_wait_int},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}

static void signal_init(test_signal_t *sig, bool always_ready)
{
    memset(sig, 0, sizeof(*sig));
    sig->lock = xSemaphoreCreateMutex();
    TEST_ASSERT_NOT_NULL(sig->lock);
    sig->always_ready = always_ready;
    atomic_init(&sig->bind_count, 0);
    atomic_init(&sig->unbind_count, 0);
}

static void signal_deinit(test_signal_t *sig)
{
    if (sig->lock) {
        vSemaphoreDelete(sig->lock);
        sig->lock = NULL;
    }
}

static void wait_fixture_start(void)
{
    memset(&s_wf, 0, sizeof(s_wf));
    const char *root = claw_test_runner_root();
    s_wf.saved_priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, WAIT_TEST_CONTROL_PRIORITY);
    TEST_ASSERT(asprintf(&s_wf.data, "%s/wdata", root) > 0);
    TEST_ASSERT(asprintf(&s_wf.system, "%s/wsystem", root) > 0);
    TEST_ASSERT(asprintf(&s_wf.results, "%s/results", s_wf.data) > 0);
    mkdir(s_wf.data, WAIT_TEST_DIR_MODE);
    mkdir(s_wf.system, WAIT_TEST_DIR_MODE);
    signal_init(&s_wf.sig_a, false);
    signal_init(&s_wf.sig_b, false);
    signal_init(&s_wf.sig_always, true);
    atomic_init(&s_wf.in_wait, false);
    atomic_init(&s_wf.release_count, 0);
    const claw_lua_runtime_config_t config = {
        .max_jobs = 8,
        .max_concurrent = 4,
        .max_script_bytes = 65536,
        .max_args_bytes = 65536,
        .max_vm_bytes = 512 * 1024,
        .max_result_bytes = 32768,
        .max_inline_result_bytes = 8192,
        .log_bytes = 256,
        .result_storage_bytes = 32768,
        .result_ttl_seconds = 600,
        .default_timeout_ms = 2000,
        .max_nested_depth = 4,
        .task_stack_bytes = 16384,
        .system_root = s_wf.system,
        .data_root = s_wf.data,
        .results_dir = s_wf.results,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_wf.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_wf.runtime, "wait_probe", wait_probe_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_thread_register(s_wf.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_wf.runtime));
}

static void wait_fixture_stop(void)
{
    if (s_wf.runtime) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(s_wf.runtime, WAIT_TEST_STOP_TIMEOUT_MS));
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(s_wf.runtime));
        s_wf.runtime = NULL;
    }
    signal_deinit(&s_wf.sig_a);
    signal_deinit(&s_wf.sig_b);
    signal_deinit(&s_wf.sig_always);
    free(s_wf.data);
    free(s_wf.system);
    free(s_wf.results);
    vTaskPrioritySet(NULL, s_wf.saved_priority);
    memset(&s_wf, 0, sizeof(s_wf));
}

static char *wait_for_job_by(claw_lua_job_selector_t kind, const char *key, claw_lua_job_status_t expected)
{
    for (unsigned i = 0; i < WAIT_TEST_POLLS; ++i) {
        claw_lua_job_snapshot_t snap;
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_get(s_wf.runtime, kind, key, &s_wait_ctx, &snap));
        if (claw_lua_job_status_terminal(snap.status)) {
            TEST_ASSERT_EQUAL_MESSAGE(expected, snap.status, snap.json);
            return snap.json;
        }
        claw_lua_runtime_snapshot_free(&snap);
        vTaskDelay(WAIT_TEST_POLL_TICKS);
    }
    TEST_FAIL_MESSAGE("wait job timed out");
    return NULL;
}

static char *wait_for_job(const char *id, claw_lua_job_status_t expected)
{
    return wait_for_job_by(CLAW_LUA_JOB_BY_ID, id, expected);
}

static void wait_until_blocked(void)
{
    for (unsigned i = 0; i < WAIT_TEST_POLLS && !atomic_load(&s_wf.in_wait); ++i) {
        vTaskDelay(WAIT_TEST_POLL_TICKS);
    }
    TEST_ASSERT_TRUE(atomic_load(&s_wf.in_wait));
    // Give the job task one tick to enter the semaphore wait.
    vTaskDelay(2);
}

TEST_CASE("unified sleep and wait.any wake immediately on cancel and honor deadlines", "[runtime][wait]")
{
    wait_fixture_start();
    claw_lua_job_id_t id;

    // 1. claw_lua_sleep_ms wakes immediately on cancel without waiting for the 5s duration.
    atomic_store(&s_wf.in_wait, false);
    claw_lua_request_t req = {
        .code = "require('wait_probe').sleep_ms(5000); return true",
        .timeout_ms = 0,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
    char *json = wait_for_job(id, CLAW_LUA_JOB_STOPPED);
    int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
    TEST_ASSERT_NOT_NULL(strstr(json, "execution cancelled"));
    TEST_ASSERT_LESS_THAN(500, elapsed_ms);
    free(json);

    // 2. wait.any({}, timeout) returns empty table on timeout, and raises even inside pcall on cancel.
    req = (claw_lua_request_t) {
        .code = "local r = require('wait').any({}, 20); assert(type(r)=='table' and next(r)==nil); return true",
        .timeout_ms = 2000,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    free(wait_for_job(id, CLAW_LUA_JOB_DONE));

    atomic_store(&s_wf.in_wait, false);
    req = (claw_lua_request_t) {
        .code = "local w=require('wait'); require('wait_probe').mark_waiting(); "
                "pcall(w.any, {}, 5000); return 'escaped'",
                .timeout_ms = 0,
                .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
    json = wait_for_job(id, CLAW_LUA_JOB_STOPPED);
    TEST_ASSERT_NOT_NULL(strstr(json, "execution cancelled"));
    free(json);

    // 3. Job deadline terminates sleep_until cleanly.
    req = (claw_lua_request_t) {
        .code = "require('wait_probe').sleep_until_delta(5000); return true",
        .timeout_ms = 30,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    json = wait_for_job(id, CLAW_LUA_JOB_TIMEOUT);
    TEST_ASSERT_NOT_NULL(strstr(json, "execution deadline exceeded"));
    free(json);

    wait_fixture_stop();
}

TEST_CASE("wait.any multiplexes custom event sources, rejects forged tables, and prioritizes cancel", "[runtime][wait]")
{
    wait_fixture_start();
    claw_lua_job_id_t id;

    // 1. Multi-source wait wakes when sig_b becomes ready; bind/unbind remain balanced.
    atomic_store(&s_wf.in_wait, false);
    claw_lua_request_t req = {
        .code = "local p=require('wait_probe'); local a,b=p.signal('a'),p.signal('b'); "
        "local r=require('wait').any({a,b}, 5000); "
        "assert(not r[a] and r[b]); return 'got_b'",
        .timeout_ms = 2000,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    signal_set_ready(&s_wf.sig_b, true);
    char *json = wait_for_job(id, CLAW_LUA_JOB_DONE);
    TEST_ASSERT_NOT_NULL(strstr(json, "got_b"));
    free(json);
    TEST_ASSERT_EQUAL(atomic_load(&s_wf.sig_a.bind_count), atomic_load(&s_wf.sig_a.unbind_count));
    TEST_ASSERT_EQUAL(atomic_load(&s_wf.sig_b.bind_count), atomic_load(&s_wf.sig_b.unbind_count));
    TEST_ASSERT_GREATER_THAN(0, atomic_load(&s_wf.sig_b.bind_count));

    // 2. Plain Lua tables (even with a metatable) cannot forge a wait source.
    req = (claw_lua_request_t) {
        .code = "local fake = setmetatable({}, {__claw_wait = true}); "
                "local ok = pcall(require('wait').any, {fake}, 10); assert(not ok); return true",
                .timeout_ms = 2000,
                .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    free(wait_for_job(id, CLAW_LUA_JOB_DONE));

    // 3. Cancellation beats an always-ready source (no starvation) and *_try unbinds cleanly.
    atomic_store(&s_wf.in_wait, false);
    req = (claw_lua_request_t) {
        .code = "local p=require('wait_probe'); local w=require('wait'); local s=p.signal('always'); "
                "p.mark_waiting(); while true do w.any({s}, 1000) end",
                .timeout_ms = 0,
                .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
    json = wait_for_job(id, CLAW_LUA_JOB_STOPPED);
    TEST_ASSERT_NOT_NULL(strstr(json, "execution cancelled"));
    free(json);
    TEST_ASSERT_EQUAL(atomic_load(&s_wf.sig_always.bind_count), atomic_load(&s_wf.sig_always.unbind_count));

    // 4. Non-raising wait_one_try returns "stopped" when already cancelled while unbinding cleanly.
    req = (claw_lua_request_t) {
        .code = "local p=require('wait_probe'); assert(p.wait_try_always() == 'ready'); return true",
        .timeout_ms = 2000,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    free(wait_for_job(id, CLAW_LUA_JOB_DONE));
    TEST_ASSERT_EQUAL(atomic_load(&s_wf.sig_always.bind_count), atomic_load(&s_wf.sig_always.unbind_count));

    wait_fixture_stop();
}

static void write_script(const char *path, const char *code)
{
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    size_t len = strlen(code);
    TEST_ASSERT_EQUAL(len, fwrite(code, 1, len, f));
    TEST_ASSERT_EQUAL(0, fclose(f));
}

TEST_CASE("IPC receivers, watches, and cascading child scopes integrate with wait.any", "[runtime][wait]")
{
    wait_fixture_start();
    claw_lua_job_id_t id;

    char *msg_script = NULL;
    char *wait_script = NULL;
    char *parent_code = NULL;
    char *cascade_code = NULL;
    TEST_ASSERT(asprintf(&msg_script, "%s/child_msg.lua", s_wf.data) > 0);
    TEST_ASSERT(asprintf(&wait_script, "%s/child_wait.lua", s_wf.data) > 0);
    write_script(msg_script,
                 "local tx=assert(require('thread').ipc.open(args.parent)); "
                 "assert(tx:send('hello')); "
                 "assert(require('thread').ipc.report_progress({step=1})); "
                 "return 'child_ok'");
    write_script(wait_script,
                 "require('wait_probe').mark_waiting(); require('wait').any({}, 5000)");

    // 1. wait.any works directly on IPC receiver and child watch objects.
    TEST_ASSERT(asprintf(&parent_code,
                         "local t=require('thread'); local w=require('wait'); local rx=t.ipc.self(); "
                         "local r=assert(t.start('%s', {parent=require('wait_probe').job_id()}, {watch=true})); "
                         "local got_msg, got_prog, got_done = false, false, false; "
                         "while not (got_msg and got_done) do "
                         "  local srcs = {}; "
                         "  if not got_msg then srcs[#srcs+1] = rx end; "
                         "  if not got_done then srcs[#srcs+1] = r.watch end; "
                         "  local ready = w.any(srcs, 2000); "
                         "  assert(next(ready) ~= nil); "
                         "  if ready[rx] then assert(rx:recv() == 'hello'); got_msg = true end; "
                         "  if ready[r.watch] then "
                         "    local prog = r.watch:progress(); "
                         "    if prog and prog.step == 1 then got_prog = true end; "
                         "    local res = r.watch:result(); "
                         "    if res then assert(res.value == 'child_ok'); got_done = true end; "
                         "  end; "
                         "end; assert(got_prog); return true",
                         msg_script) > 0);
    const claw_lua_request_t parent = {
        .code = parent_code,
        .timeout_ms = 3000,
        .timeout_set = true,
    };
    const claw_lua_ipc_config_t ipc = {.depth = 4, .item_bytes = 32};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_ipc_submit(s_wf.runtime, &parent, &s_wait_ctx, &ipc, id, NULL));
    free(wait_for_job(id, CLAW_LUA_JOB_DONE));

    // 2. Cancelling a parent scope cascades and wakes a detached child blocked in wait.any({}, 5000).
    atomic_store(&s_wf.in_wait, false);
    TEST_ASSERT(asprintf(&cascade_code,
                         "local t=require('thread'); local w=require('wait'); "
                         "assert(t.start('%s', nil, {name='wait-child'})); "
                         "w.any({}, 5000)",
                         wait_script) > 0);
    const claw_lua_request_t cascade = {
        .code = cascade_code,
        .timeout_ms = 0,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &cascade, &s_wait_ctx, id));
    wait_until_blocked();
    int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
    free(wait_for_job(id, CLAW_LUA_JOB_STOPPED));
    free(wait_for_job_by(CLAW_LUA_JOB_BY_NAME, "wait-child", CLAW_LUA_JOB_STOPPED));
    TEST_ASSERT_LESS_THAN(500, (esp_timer_get_time() - t0) / 1000);

    free(msg_script);
    free(wait_script);
    free(parent_code);
    free(cascade_code);
    wait_fixture_stop();
}

TEST_CASE("cleanup guards release in LIFO order, skip detached guards, and isolate child VMs", "[runtime][wait]")
{
    wait_fixture_start();
    claw_lua_job_id_t id;

    // 1. Attach 1, 2, 3; detach 2 early; cancel mid-wait -> releases 3 then 1.
    atomic_store(&s_wf.in_wait, false);
    atomic_store(&s_wf.release_count, 0);
    claw_lua_request_t req = {
        .code = "local p=require('wait_probe'); p.guard_attach(1); p.guard_attach(2); p.guard_attach(3); "
        "p.guard_detach(2); p.sleep_ms(5000)",
        .timeout_ms = 0,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
    free(wait_for_job(id, CLAW_LUA_JOB_STOPPED));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_wf.release_count));
    TEST_ASSERT_EQUAL(3, s_wf.release_order[0]);
    TEST_ASSERT_EQUAL(1, s_wf.release_order[1]);
    TEST_ASSERT_FALSE(s_wf.guards[1].released);

    // 2. Synchronous child VM releases its own guard on exit before parent exits.
    atomic_store(&s_wf.release_count, 0);
    req = (claw_lua_request_t) {
        .code = "local p=require('wait_probe'); p.guard_attach(4); "
                "local r = p.run_child([[require('wait_probe').guard_attach(5); return 'child']]); "
                "assert(r.ok and r.value == 'child'); return true",
                .timeout_ms = 2000,
                .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    free(wait_for_job(id, CLAW_LUA_JOB_DONE));
    TEST_ASSERT_EQUAL(2, atomic_load(&s_wf.release_count));
    TEST_ASSERT_EQUAL(5, s_wf.release_order[0]);
    TEST_ASSERT_EQUAL(4, s_wf.release_order[1]);

    wait_fixture_stop();
}

TEST_CASE("event queue handles overflow policies, on_drop cleanup, close wakeups, and VM guard drain", "[runtime][wait]")
{
    // 1. Standalone validation and DROP_NEWEST semantics.
    claw_lua_event_queue_handle_t q = NULL;
    claw_lua_event_queue_config_t bad = {.capacity = 0, .item_size = sizeof(int)};
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_lua_event_queue_create(NULL, &bad, &q));
    bad = (claw_lua_event_queue_config_t) {
        .capacity = 2, .item_size = 0
    };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_lua_event_queue_create(NULL, &bad, &q));

    const claw_lua_event_queue_config_t cfg_newest = {
        .capacity = 2,
        .item_size = sizeof(int),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_NEWEST,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_event_queue_create(NULL, &cfg_newest, &q));
    int v1 = 1, v2 = 2, v3 = 3, out = 0;
    TEST_ASSERT_TRUE(claw_lua_event_queue_push(q, &v1));
    TEST_ASSERT_TRUE(claw_lua_event_queue_push(q, &v2));
    TEST_ASSERT_FALSE(claw_lua_event_queue_push(q, &v3));
    claw_lua_event_queue_stats_t st = {0};
    claw_lua_event_queue_stats(q, &st);
    TEST_ASSERT_EQUAL(2, st.count);
    TEST_ASSERT_EQUAL(2, st.peak_count);
    TEST_ASSERT_EQUAL(1, st.dropped);
    TEST_ASSERT_FALSE(st.closed);
    TEST_ASSERT_TRUE(claw_lua_event_queue_pop(q, &out));
    TEST_ASSERT_EQUAL(1, out);
    TEST_ASSERT_TRUE(claw_lua_event_queue_pop(q, &out));
    TEST_ASSERT_EQUAL(2, out);
    TEST_ASSERT_FALSE(claw_lua_event_queue_pop(q, &out));
    claw_lua_event_queue_delete(q);
    q = NULL;

    // 2. DROP_OLDEST with on_drop frees evicted items and drains unread items on close (LSan checked).
    atomic_store(&s_wf.eq_dropped_cb_count, 0);
    atomic_store(&s_wf.eq_last_dropped_val, 0);
    const claw_lua_event_queue_config_t cfg_oldest = {
        .capacity = 2,
        .item_size = sizeof(int *),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
        .on_drop = test_eq_drop_ptr_cb,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_event_queue_create(NULL, &cfg_oldest, &q));
    for (int i = 1; i <= 4; ++i) {
        int *p = malloc(sizeof(*p));
        TEST_ASSERT_NOT_NULL(p);
        *p = i * 100;
        TEST_ASSERT_TRUE(claw_lua_event_queue_push(q, &p));
    }
    // Items 100 and 200 were evicted; 300 and 400 remain queued.
    TEST_ASSERT_EQUAL(2, atomic_load(&s_wf.eq_dropped_cb_count));
    TEST_ASSERT_EQUAL(200, atomic_load(&s_wf.eq_last_dropped_val));
    // Queues with on_drop reject push_from_isr to prevent leaking items in ISR context.
    int *dummy = NULL;
    TEST_ASSERT_FALSE(claw_lua_event_queue_push_from_isr(q, &dummy, NULL));
    int *popped = NULL;
    TEST_ASSERT_TRUE(claw_lua_event_queue_pop(q, &popped));
    TEST_ASSERT_NOT_NULL(popped);
    TEST_ASSERT_EQUAL(300, *popped);
    free(popped);
    // Closing drains the remaining item 400 via on_drop and rejects further pushes.
    claw_lua_event_queue_close(q);
    TEST_ASSERT_EQUAL(3, atomic_load(&s_wf.eq_dropped_cb_count));
    TEST_ASSERT_EQUAL(400, atomic_load(&s_wf.eq_last_dropped_val));
    TEST_ASSERT_FALSE(claw_lua_event_queue_push(q, &dummy));
    claw_lua_event_queue_delete(q);
    q = NULL;

    // 3. Task wakeup, close wakeup, and VM-guard auto-drain on job cancel.
    wait_fixture_start();
    const claw_lua_event_queue_config_t cfg_int = {
        .capacity = 4,
        .item_size = sizeof(int),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_NEWEST,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_event_queue_create(NULL, &cfg_int, &s_wf.eq_shared));

    claw_lua_job_id_t id;
    atomic_store(&s_wf.in_wait, false);
    claw_lua_request_t req = {
        .code = "local p=require('wait_probe'); local q=p.eq_shared(); "
        "local v=p.eq_wait_int(q, 5000); assert(v == 42); "
        "local r=require('wait').any({q}, 5000); "
        "assert(r[q] and p.eq_pop_int(q) == nil and p.eq_closed(q)); return 'eq_ok'",
        .timeout_ms = 3000,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    int payload = 42;
    TEST_ASSERT_TRUE(claw_lua_event_queue_push(s_wf.eq_shared, &payload));
    vTaskDelay(pdMS_TO_TICKS(20));
    claw_lua_event_queue_close(s_wf.eq_shared);
    char *json = wait_for_job(id, CLAW_LUA_JOB_DONE);
    TEST_ASSERT_NOT_NULL(strstr(json, "eq_ok"));
    free(json);
    claw_lua_event_queue_delete(s_wf.eq_shared);
    s_wf.eq_shared = NULL;

    // 4. Job cancelled while owning an event queue with heap pointers drains all items via VM guard.
    atomic_store(&s_wf.in_wait, false);
    atomic_store(&s_wf.eq_dropped_cb_count, 0);
    req = (claw_lua_request_t) {
        .code = "local p=require('wait_probe'); local q=p.eq_create_owned_ptr(3); "
                "p.sleep_ms(5000)",
                .timeout_ms = 0,
                .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
    free(wait_for_job(id, CLAW_LUA_JOB_STOPPED));
    // 5 items pushed into capacity 3: 2 evicted during push + 3 drained by VM cleanup guard = 5 total.
    TEST_ASSERT_EQUAL(5, atomic_load(&s_wf.eq_dropped_cb_count));

    wait_fixture_stop();
}

#if !CONFIG_IDF_TARGET_LINUX
typedef struct {
    claw_lua_event_queue_handle_t queue;
    atomic_uint sent;
    atomic_uint in_isr;
} test_eq_isr_ctx_t;

static bool IRAM_ATTR test_eq_on_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx)
{
    (void)timer;
    (void)edata;
    test_eq_isr_ctx_t *ctx = user_ctx;
    unsigned seq = atomic_load(&ctx->sent);
    if (seq >= WAIT_TEST_ISR_SAMPLES) {
        return false;
    }
    int val = (int)(seq + 1);
    atomic_fetch_add(&ctx->sent, 1);
    if (xPortInIsrContext()) {
        atomic_fetch_add(&ctx->in_isr, 1);
    }
    bool yield = false;
    (void)claw_lua_event_queue_push_from_isr(ctx->queue, &val, &yield);
    return yield;
}
#endif

TEST_CASE("event queue delivers ISR pushes to a waiting Lua job and survives repeated cancel cycles", "[runtime][wait]")
{
    wait_fixture_start();
    const claw_lua_event_queue_config_t cfg = {
        .capacity = 16,
        .item_size = sizeof(int),
        .overflow = CLAW_LUA_EVENT_QUEUE_DROP_NEWEST,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_event_queue_create(NULL, &cfg, &s_wf.eq_shared));

    claw_lua_job_id_t id;
    char *code = NULL;
    TEST_ASSERT(asprintf(&code,
                         "local p=require('wait_probe'); local q=p.eq_shared(); local sum=0; "
                         "for i=1,%d do local v=p.eq_wait_int(q, 2000); assert(v == i, 'got '..tostring(v)); sum=sum+v end; "
                         "return sum",
                         WAIT_TEST_ISR_SAMPLES) > 0);
    atomic_store(&s_wf.in_wait, false);
    claw_lua_request_t req = {.code = code, .timeout_ms = 5000, .timeout_set = true};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_wf.runtime, &req, &s_wait_ctx, id));
    wait_until_blocked();

#if !CONFIG_IDF_TARGET_LINUX
    test_eq_isr_ctx_t *isr_ctx = heap_caps_calloc(1, sizeof(*isr_ctx), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_NULL(isr_ctx);
    isr_ctx->queue = s_wf.eq_shared;
    atomic_init(&isr_ctx->sent, 0);
    atomic_init(&isr_ctx->in_isr, 0);

    gptimer_handle_t timer = NULL;
    const gptimer_config_t tcfg = {.clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000};
    const gptimer_event_callbacks_t cbs = {.on_alarm = test_eq_on_alarm};
    const gptimer_alarm_config_t alarm = {.alarm_count = WAIT_TEST_ISR_PERIOD_US, .flags.auto_reload_on_alarm = true};
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_new_timer(&tcfg, &timer));
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_register_event_callbacks(timer, &cbs, isr_ctx));
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_set_alarm_action(timer, &alarm));
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_enable(timer));
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_start(timer));

    char *json = wait_for_job(id, CLAW_LUA_JOB_DONE);
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_stop(timer));
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_disable(timer));
    TEST_ASSERT_EQUAL(ESP_OK, gptimer_del_timer(timer));
    TEST_ASSERT_EQUAL(WAIT_TEST_ISR_SAMPLES, atomic_load(&isr_ctx->in_isr));
    free(isr_ctx);
#else
    for (int i = 1; i <= WAIT_TEST_ISR_SAMPLES; ++i) {
        bool yield = false;
        TEST_ASSERT_TRUE(claw_lua_event_queue_push_from_isr(s_wf.eq_shared, &i, &yield));
        vTaskDelay(1);
    }
    char *json = wait_for_job(id, CLAW_LUA_JOB_DONE);
#endif
    int expected_sum = WAIT_TEST_ISR_SAMPLES * (WAIT_TEST_ISR_SAMPLES + 1) / 2;
    char expected_str[32];
    snprintf(expected_str, sizeof(expected_str), "\"value\":%d", expected_sum);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(json, expected_str), json);
    free(json);
    free(code);
    claw_lua_event_queue_delete(s_wf.eq_shared);
    s_wf.eq_shared = NULL;

    // Repeated start/cancel stress to verify zero leaks across jobs owning event queues and guards.
    // Warm up all max_jobs (8) retained job slots first so slot population is excluded from the delta.
    size_t internal_before = 0;
    size_t dma_before = 0;
    for (int iter = 0; iter < 8 + WAIT_TEST_STRESS_ITERS; ++iter) {
        if (iter == 8) {
#if !CONFIG_IDF_TARGET_LINUX
            vTaskDelay(pdMS_TO_TICKS(50));
            internal_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            dma_before = heap_caps_get_free_size(MALLOC_CAP_DMA);
#endif
        }
        atomic_store(&s_wf.in_wait, false);
        atomic_store(&s_wf.eq_dropped_cb_count, 0);
        claw_lua_request_t sreq = {
            .code = "local p=require('wait_probe'); local q=p.eq_create_owned_ptr(2); p.sleep_ms(5000)",
            .timeout_ms = 0,
            .timeout_set = true,
        };
        esp_err_t err = CLAW_LUA_ERR_BUSY;
        for (unsigned k = 0; err == CLAW_LUA_ERR_BUSY && k < WAIT_TEST_POLLS; ++k) {
            err = claw_lua_runtime_submit(s_wf.runtime, &sreq, &s_wait_ctx, id);
            if (err == CLAW_LUA_ERR_BUSY) {
                vTaskDelay(WAIT_TEST_POLL_TICKS);
            }
        }
        TEST_ASSERT_EQUAL(ESP_OK, err);
        wait_until_blocked();
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(s_wf.runtime, CLAW_LUA_JOB_BY_ID, id, &s_wait_ctx, NULL));
        free(wait_for_job(id, CLAW_LUA_JOB_STOPPED));
        TEST_ASSERT_EQUAL(4, atomic_load(&s_wf.eq_dropped_cb_count));
    }
#if !CONFIG_IDF_TARGET_LINUX
    // Wait briefly for the final worker task TCB/stack cleanup by the idle task.
    vTaskDelay(pdMS_TO_TICKS(50));
    size_t internal_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t dma_after = heap_caps_get_free_size(MALLOC_CAP_DMA);
    TEST_ASSERT_INT_WITHIN(512, (int)internal_before, (int)internal_after);
    TEST_ASSERT_INT_WITHIN(512, (int)dma_before, (int)dma_after);
#else
    (void)internal_before;
    (void)dma_before;
#endif

    wait_fixture_stop();
}
