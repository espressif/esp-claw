/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Test builds only. Both ping-pong directions carry the full payload.
#include "sdkconfig.h"
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "claw_lua_ipc.h"
#include "claw_lua_wait.h"
#include "claw_task.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "lua_module_thread.h"

#define BENCH_MAX_SAMPLES 10000
#define BENCH_WAIT_US 3000000
typedef struct {
    QueueHandle_t inbox, ack;
    SemaphoreHandle_t done;
    unsigned count;
    unsigned char data[];
} echo_t;
typedef struct {
    uint32_t count, used;
    int64_t started, sample;
    size_t internal, psram;
    uint32_t values[];
} samples_t;

static void echo_task(void *arg)
{
    echo_t *echo = arg;
    for (unsigned i = 0; i < echo->count; i++) {
        xQueueReceive(echo->inbox, echo->data, portMAX_DELAY);
        xQueueSend(echo->ack, echo->data, portMAX_DELAY);
    }
    xSemaphoreGive(echo->done);
    claw_task_delete(NULL);
}

static int compare_us(const void *a, const void *b)
{
    uint32_t left = *(const uint32_t *)a, right = *(const uint32_t *)b;
    return (left > right) - (left < right);
}

static samples_t *new_samples(lua_State *L, lua_Integer n)
{
    luaL_argcheck(L, n >= 1 && n <= BENCH_MAX_SAMPLES, 1, "sample count outside 1..10000");
    samples_t *s = lua_newuserdatauv(L, sizeof(*s) + (size_t)n * sizeof(*s->values), 0);
    *s = (samples_t) {
        .count = n
    };
    luaL_setmetatable(L, "thread.benchmark.samples");
    return s;
}

static void start_sample(samples_t *s)
{
    if (!s->used) {
        s->internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s->psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s->started = esp_timer_get_time();
    }
    s->sample = esp_timer_get_time();
}

static int report(lua_State *L, samples_t *s)
{
    int64_t elapsed = esp_timer_get_time() - s->started;
    qsort(s->values, s->used, sizeof(*s->values), compare_us);
    lua_createtable(L, 0, 9);
#define NUMBER(key, value) do { lua_pushnumber(L, (lua_Number)(value)); lua_setfield(L, -2, key); } while (0)
    NUMBER("count", s->used);
    NUMBER("p50_us", s->values[(s->used - 1) / 2]);
    NUMBER("p99_us", s->values[((size_t)s->used * 99 + 99) / 100 - 1]);
    NUMBER("roundtrips_per_second", elapsed ? (double)s->used * 1000000 / elapsed : 0);
    NUMBER("internal_before", s->internal);
    NUMBER("internal_after", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    NUMBER("psram_before", s->psram);
    NUMBER("psram_after", heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
#undef NUMBER
    return 1;
}

static int pure_c(lua_State *L)
{
    lua_Integer n = luaL_checkinteger(L, 1), size = luaL_checkinteger(L, 2);
    luaL_argcheck(L, size == 32 || size == 512, 2, "benchmark 32 or 512 bytes");
    samples_t *s = new_samples(L, n);
    int64_t cold = esp_timer_get_time();
    unsigned char *data = lua_newuserdatauv(L, size, 0);
    memset(data, 0x5a, size);
    echo_t *echo = lua_newuserdatauv(L, sizeof(*echo) + size, 0);
    echo->count = (unsigned)n + 1;
    echo->inbox = xQueueCreate(1, size);
    echo->ack = xQueueCreate(1, size);
    echo->done = xSemaphoreCreateCounting(1, 0);
    const claw_task_config_t cfg = {.name = "ipc_c_echo", .priority = 5, .core_id = tskNO_AFFINITY,
                                    .stack_size = 4096, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                   };
    bool ok = echo->inbox && echo->ack && echo->done && claw_task_create(&cfg, echo_task, echo, NULL) == pdPASS;
    if (ok) {
        xQueueSend(echo->inbox, data, portMAX_DELAY);
        xQueueReceive(echo->ack, data, portMAX_DELAY);
        cold = esp_timer_get_time() - cold;
        for (unsigned i = 0; i < (unsigned)n; i++) {
            start_sample(s);
            xQueueSend(echo->inbox, data, portMAX_DELAY);
            xQueueReceive(echo->ack, data, portMAX_DELAY);
            s->values[s->used++] = esp_timer_get_time() - s->sample;
        }
        xSemaphoreTake(echo->done, portMAX_DELAY);
        report(L, s);
        lua_pushnumber(L, (lua_Number)cold); lua_setfield(L, -2, "cold_us");
        // FreeRTOS copies into the two queues allocated before the timing loop.
        lua_pushinteger(L, 0); lua_setfield(L, -2, "backing_allocations");
    }
    if (echo->inbox) {
        vQueueDelete(echo->inbox);
    }
    if (echo->ack) {
        vQueueDelete(echo->ack);
    }
    if (echo->done) {
        vSemaphoreDelete(echo->done);
    }
    if (!ok) {
        return luaL_error(L, "native echo task could not start");
    }
    return 1;
}

static bool bench_ipc_ready(void *ctx)
{
    return claw_lua_ipc_peek_ready(ctx, CLAW_IPC_INBOX) != 0;
}

static const claw_lua_wait_ops_t s_bench_ipc_ops = {
    .ready = bench_ipc_ready,
};

static int native_to_lua(lua_State *L)
{
    lua_Integer n = luaL_checkinteger(L, 1);
    size_t size;
    const char *data = luaL_checklstring(L, 2, &size);
    claw_lua_ipc_handle_t tx = claw_lua_ipc_check_sender(L, 3), rx = claw_lua_ipc_self(L);
    samples_t *s = new_samples(L, n);
    char *output = lua_newuserdatauv(L, size, 0);
    const claw_lua_wait_source_t src = {.ops = &s_bench_ipc_ops, .ctx = rx};
    for (unsigned i = 0; i < (unsigned)n; i++) {
        size_t got = 0;
        start_sample(s);
        if (claw_lua_ipc_send(tx, data, size) != ESP_OK) {
            return luaL_error(L, "send failed");
        }
        esp_err_t err;
        while ((err = claw_lua_ipc_recv(rx, output, size, &got)) == ESP_ERR_NOT_FINISHED) {
            if (claw_lua_wait_any_until_try(L, &src, 1, s->sample + BENCH_WAIT_US, NULL) != CLAW_LUA_WAIT_READY) {
                break;
            }
        }
        if (err != ESP_OK || got != size || memcmp(output, data, size)) {
            return luaL_error(L, "invalid echo");
        }
        s->values[s->used++] = esp_timer_get_time() - s->sample;
    }
    return report(L, s);
}

static int sampler(lua_State *L)
{
    new_samples(L, luaL_checkinteger(L, 1));
    return 1;
}

static int begin(lua_State *L)
{
    samples_t *s = luaL_checkudata(L, 1, "thread.benchmark.samples");
    luaL_argcheck(L, s->used < s->count, 1, "sampler is full");
    start_sample(s);
    return 0;
}

static int finish(lua_State *L)
{
    samples_t *s = luaL_checkudata(L, 1, "thread.benchmark.samples");
    luaL_argcheck(L, s->sample && s->used < s->count, 1, "no active sample");
    s->values[s->used++] = esp_timer_get_time() - s->sample;
    s->sample = 0;
    return 0;
}

static int summary(lua_State *L)
{
    samples_t *s = luaL_checkudata(L, 1, "thread.benchmark.samples");
    luaL_argcheck(L, s->used == s->count, 1, "incomplete samples");
    return report(L, s);
}

static int clock_us(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)(esp_timer_get_time() & INT32_MAX));
    return 1;
}

static int context(lua_State *L)
{
    lua_pushstring(L, claw_lua_runtime_script_path(L));
    lua_pushstring(L, claw_lua_runtime_job_id(L));
    return 2;
}

void lua_module_thread_push_benchmark(lua_State *L)
{
    static const luaL_Reg methods[] = {{"begin", begin}, {"finish", finish}, {"summary", summary}, {NULL, NULL}};
    static const luaL_Reg api[] = {{"c_to_c", pure_c}, {"c_to_lua", native_to_lua}, {"sampler", sampler},
        {"clock_us", clock_us}, {"context", context}, {"legacy_allocations", thread_sync_benchmark_allocations}, {NULL, NULL}
    };
    luaL_newmetatable(L, "thread.benchmark.samples");
    lua_newtable(L); luaL_setfuncs(L, methods, 0); lua_setfield(L, -2, "__index");
    lua_pushboolean(L, false); lua_setfield(L, -2, "__metatable"); lua_pop(L, 1);
    lua_newtable(L); luaL_setfuncs(L, api, 0);
}
#endif
