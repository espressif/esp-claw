/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include <stdlib.h>
#include "cJSON.h"
#include "esp_err.h"
#include "esp_log.h"
#include "claw_test_runner.h"
#include "lua_module_runtime.h"
#include "lua_module_time.h"
#include "lua_module_thread.h"
#include "sdkconfig.h"
#include "unity.h"
#if !CONFIG_IDF_TARGET_LINUX
#include "thread_test_isr.h"
#endif

#define TEST_OUTPUT_SIZE          4096
#define TEST_PATH_BYTES           256
#define TEST_STOP_TIMEOUT         3000
#define TEST_BENCHMARK_ROUNDS     10000
// Two payload sizes times four transports.
#define TEST_BENCHMARK_ROWS       8
#define TEST_BENCHMARK_TIMEOUT_MS 120000
#define TEST_CANCEL_SAMPLES       20

static const char *TAG = "thread_test_app";
static claw_lua_runtime_handle_t s_runtime;
static char s_lua_dir[TEST_PATH_BYTES];
static char s_thread_dir[TEST_PATH_BYTES];
static char s_harness_path[TEST_PATH_BYTES];
static char s_results_dir[TEST_PATH_BYTES];
static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test"};

extern const uint8_t lua_blocking_recv_lua_start[] asm("_binary_blocking_recv_lua_start");
extern const uint8_t lua_blocking_recv_lua_end[] asm("_binary_blocking_recv_lua_end");
extern const uint8_t lua_consumer_lua_start[] asm("_binary_consumer_lua_start");
extern const uint8_t lua_consumer_lua_end[] asm("_binary_consumer_lua_end");
extern const uint8_t lua_echo_child_lua_start[] asm("_binary_echo_child_lua_start");
extern const uint8_t lua_echo_child_lua_end[] asm("_binary_echo_child_lua_end");
extern const uint8_t lua_harness_lua_start[] asm("_binary_harness_lua_start");
extern const uint8_t lua_harness_lua_end[] asm("_binary_harness_lua_end");
extern const uint8_t lua_lock_holder_lua_start[] asm("_binary_lock_holder_lua_start");
extern const uint8_t lua_lock_holder_lua_end[] asm("_binary_lock_holder_lua_end");
extern const uint8_t lua_lock_waiter_lua_start[] asm("_binary_lock_waiter_lua_start");
extern const uint8_t lua_lock_waiter_lua_end[] asm("_binary_lock_waiter_lua_end");
extern const uint8_t lua_producer_lua_start[] asm("_binary_producer_lua_start");
extern const uint8_t lua_producer_lua_end[] asm("_binary_producer_lua_end");
extern const uint8_t lua_sync_echo_lua_start[] asm("_binary_sync_echo_lua_start");
extern const uint8_t lua_sync_echo_lua_end[] asm("_binary_sync_echo_lua_end");
extern const uint8_t lua_benchmark_lua_start[] asm("_binary_thread_ipc_benchmark_lua_start");
extern const uint8_t lua_benchmark_lua_end[] asm("_binary_thread_ipc_benchmark_lua_end");
extern const uint8_t lua_cancel_latency_lua_start[] asm("_binary_thread_ipc_cancel_latency_lua_start");
extern const uint8_t lua_cancel_latency_lua_end[] asm("_binary_thread_ipc_cancel_latency_lua_end");
extern const uint8_t lua_parent_example_lua_start[] asm("_binary_thread_parent_lua_start");
extern const uint8_t lua_parent_example_lua_end[] asm("_binary_thread_parent_lua_end");
extern const uint8_t lua_child_a_example_lua_start[] asm("_binary_thread_child_a_lua_start");
extern const uint8_t lua_child_a_example_lua_end[] asm("_binary_thread_child_a_lua_end");
extern const uint8_t lua_child_b_example_lua_start[] asm("_binary_thread_child_b_lua_start");
extern const uint8_t lua_child_b_example_lua_end[] asm("_binary_thread_child_b_lua_end");

typedef struct {
    const char *name;
    const uint8_t *start;
    const uint8_t *end;
} test_lua_asset_t;

static const test_lua_asset_t s_lua_assets[] = {
    { "blocking_recv.lua", lua_blocking_recv_lua_start, lua_blocking_recv_lua_end },
    { "consumer.lua", lua_consumer_lua_start, lua_consumer_lua_end },
    { "echo_child.lua", lua_echo_child_lua_start, lua_echo_child_lua_end },
    { "harness.lua", lua_harness_lua_start, lua_harness_lua_end },
    { "lock_holder.lua", lua_lock_holder_lua_start, lua_lock_holder_lua_end },
    { "lock_waiter.lua", lua_lock_waiter_lua_start, lua_lock_waiter_lua_end },
    { "producer.lua", lua_producer_lua_start, lua_producer_lua_end },
    { "sync_echo.lua", lua_sync_echo_lua_start, lua_sync_echo_lua_end },
    { "thread_ipc_benchmark.lua", lua_benchmark_lua_start, lua_benchmark_lua_end },
    { "thread_ipc_cancel_latency.lua", lua_cancel_latency_lua_start, lua_cancel_latency_lua_end },
    { "thread_parent.lua", lua_parent_example_lua_start, lua_parent_example_lua_end },
    { "thread_child_a.lua", lua_child_a_example_lua_start, lua_child_a_example_lua_end },
    { "thread_child_b.lua", lua_child_b_example_lua_start, lua_child_b_example_lua_end },
};

static esp_err_t ensure_dir(const char *path)
{
    struct stat st;

    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    if (mkdir(path, 0775) == 0 || errno == EEXIST) {
        return ESP_OK;
    }
    ESP_LOGE(TAG, "mkdir failed: path=%s errno=%d", path, errno);
    return ESP_FAIL;
}

static esp_err_t write_asset(const test_lua_asset_t *asset)
{
    FILE *file;
    size_t size;
    char path[TEST_PATH_BYTES];

    if (!asset || !asset->name || !asset->start || !asset->end || asset->end < asset->start) {
        return ESP_ERR_INVALID_ARG;
    }
    if (snprintf(path, sizeof(path), "%s/%s", s_thread_dir, asset->name) >= (int)sizeof(path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    size = (size_t)(asset->end - asset->start);
    if (size > 0 && asset->start[size - 1] == '\0') {
        size--;
    }

    file = fopen(path, "wb");
    if (!file) {
        ESP_LOGE(TAG, "open failed: path=%s errno=%d", path, errno);
        return ESP_FAIL;
    }
    size_t written = fwrite(asset->start, 1, size, file);
    if (written != size) {
        fclose(file);
        ESP_LOGE(TAG,
                 "write failed: path=%s written=%u size=%u errno=%d",
                 path,
                 (unsigned)written,
                 (unsigned)size,
                 errno);
        return ESP_FAIL;
    }
    if (fclose(file) != 0) {
        ESP_LOGE(TAG, "close failed: path=%s errno=%d", path, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t prepare_lua_scripts(void)
{
    esp_err_t err = ensure_dir(s_lua_dir);
    if (err != ESP_OK) {
        return err;
    }
    err = ensure_dir(s_thread_dir);
    if (err != ESP_OK) {
        return err;
    }
    for (size_t i = 0; i < sizeof(s_lua_assets) / sizeof(s_lua_assets[0]); i++) {
        err = write_asset(&s_lua_assets[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t init_lua_runtime(void)
{
    const claw_lua_runtime_config_t config = {
        .max_jobs = 16, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536,
        .max_vm_bytes = 512 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 4096,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = 10000, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = claw_test_runner_root(), .results_dir = s_results_dir,
    };
    esp_err_t err = claw_lua_runtime_create(&config, &s_runtime);
    if (err != ESP_OK) {
        return err;
    }
    err = lua_module_thread_register(s_runtime);
    if (err == ESP_OK) {
        err = lua_module_time_register(s_runtime, NULL);
    }
    if (err == ESP_OK) {
        err = lua_module_runtime_register(s_runtime);
    }
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(s_runtime, "json", claw_lua_json_open, NULL, NULL);
    }
    return err == ESP_OK ? claw_lua_runtime_start(s_runtime) : err;
}

static void run_lua_file(const char *path, const char *args_json, uint32_t timeout_ms, const char *expected)
{
    claw_lua_request_t request = {.path = path, .args_json = args_json, .timeout_ms = timeout_ms, .timeout_set = true};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, &request, &s_context, id));
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, timeout_ms + 1000, &snapshot));
    printf("Lua job '%s': %s\n", path, snapshot.json);
    claw_lua_job_status_t status = snapshot.status;
    claw_lua_runtime_snapshot_free(&snapshot);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, status);
    char *tail = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_tail(s_runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, 0, TEST_OUTPUT_SIZE, &tail));
    bool matched = !expected || strstr(tail, expected) != NULL;
    printf("%s\n", tail);
    claw_lua_runtime_buffer_free(tail);
    TEST_ASSERT_TRUE(matched);
}

static void run_lua_case(const char *case_name, uint32_t timeout_ms, const char *expected)
{
    char *args_json = NULL;
    TEST_ASSERT_TRUE(asprintf(&args_json, "{\"case\":\"%s\",\"base\":\"%s\"}", case_name, s_thread_dir) > 0);
    run_lua_file(s_harness_path, args_json, timeout_ms, expected);
    free(args_json);
}

static void set_path(char *out, const char *leaf)
{
    TEST_ASSERT(snprintf(out, TEST_PATH_BYTES, "%s/%s", claw_test_runner_root(), leaf) < TEST_PATH_BYTES);
}

void claw_test_case_setup(void)
{
    set_path(s_lua_dir, "scripts");
    set_path(s_thread_dir, "thread_test");
    set_path(s_harness_path, "thread_test/harness.lua");
    set_path(s_results_dir, "lua_results");
    TEST_ASSERT_EQUAL(ESP_OK, prepare_lua_scripts());
    TEST_ASSERT_EQUAL(ESP_OK, init_lua_runtime());
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(s_runtime, TEST_STOP_TIMEOUT));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
    run_lua_case("cleanup_all", 5000, "cleanup_all ok");
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(s_runtime, TEST_STOP_TIMEOUT));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(s_runtime));
    s_runtime = NULL;
}

TEST_CASE("thread functional: require module exposes job and sync APIs", "[thread][functional]")
{
    run_lua_case("api", 5000, "api ok");
}

TEST_CASE("job inbox, latest progress, stream overflow and cancellation", "[thread][ipc]")
{
    run_lua_case("ipc_flow", 5000, "ipc_flow ok");
    run_lua_case("ipc_pinned", 15000, "case ipc_pinned ok");
}

#if !CONFIG_IDF_TARGET_LINUX
TEST_CASE("hardware timer interrupt wakes the Lua owner", "[thread][ipc]")
{
    thread_test_isr_result_t result;
    TEST_ASSERT_EQUAL(ESP_OK, thread_test_isr(s_runtime, &s_context, &result));
    TEST_ASSERT_EQUAL_UINT(THREAD_TEST_ISR_SAMPLES, result.alarms);
    TEST_ASSERT_EQUAL_UINT(THREAD_TEST_ISR_SAMPLES, result.in_isr);
    TEST_ASSERT_EQUAL_UINT(THREAD_TEST_ISR_SAMPLES, result.lua_wakeups);
}
#endif

TEST_CASE("thread functional: run passes args and captures output", "[thread][functional]")
{
    run_lua_case("run_args", 5000, "run_args ok");
}

TEST_CASE("thread_parent example hands off through queue, semaphore and lock", "[thread][example]")
{
    char path[TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/thread_parent.lua", s_thread_dir) < (int)sizeof(path));
    run_lua_file(path, NULL, 10000, "thread_parent ok");
}

TEST_CASE("thread job: start list get and named replace", "[thread][job]")
{
    run_lua_case("job_named_replace", 10000, "job_named_replace ok");
}

TEST_CASE("thread job: exclusive rejects concurrent job unless replace", "[thread][job]")
{
    run_lua_case("job_exclusive", 10000, "job_exclusive ok");
}

TEST_CASE("thread sync: queue preserves order binary payload and timeout", "[thread][sync]")
{
    run_lua_case("queue_semantics", 5000, "queue_semantics ok");
}

TEST_CASE("thread sync: semaphore counting behavior", "[thread][sync]")
{
    run_lua_case("semaphore_counting", 5000, "semaphore_counting ok");
}

TEST_CASE("thread sync: lock ownership and contention", "[thread][sync]")
{
    run_lua_case("lock_contention", 10000, "lock_contention ok");
}

TEST_CASE("thread stop: stop unblocks queue recv", "[thread][stop]")
{
    run_lua_case("stop_queue", 10000, "stop_queue ok");
}

TEST_CASE("thread stop: stop unblocks lock wait", "[thread][stop]")
{
    run_lua_case("stop_lock", 10000, "stop_lock ok");
}

TEST_CASE("thread error: invalid args and opts", "[thread][error]")
{
    run_lua_case("invalid_args_opts", 5000, "invalid_args_opts ok");
}

TEST_CASE("thread error: sync invalid names and duplicate objects", "[thread][error]")
{
    run_lua_case("sync_errors", 5000, "sync_errors ok");
}

TEST_CASE("thread stability: repeated create communicate cleanup cycles", "[thread][stability]")
{
    run_lua_case("stability_cycles", 20000, "stability_cycles ok");
}

TEST_CASE("thread concurrency: multiple producers consumers", "[thread][concurrency]")
{
    run_lua_case("concurrency", 15000, "concurrency ok");
}

// Runs a benchmark script, prints its report and returns the parsed job snapshot JSON.
static cJSON *run_benchmark(const char *name, int count)
{
    char path[TEST_PATH_BYTES], args[TEST_PATH_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "thread_test/%s", name) < (int)sizeof(args));
    set_path(path, args);
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"count\":%d}", count) < (int)sizeof(args));
    const claw_lua_request_t request = {
        .path = path, .args_json = args, .timeout_ms = TEST_BENCHMARK_TIMEOUT_MS, .timeout_set = true
    };
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, &request, &s_context, id));
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, CLAW_LUA_JOB_BY_ID, id, &s_context, TEST_BENCHMARK_TIMEOUT_MS + 1000, &snapshot));
    printf("%s: %s\n", name, snapshot.json);
    cJSON *report = cJSON_Parse(snapshot.json);
    claw_lua_job_status_t status = snapshot.status;
    claw_lua_runtime_snapshot_free(&snapshot);
    if (status != CLAW_LUA_JOB_DONE) {
        cJSON_Delete(report);
        TEST_FAIL_MESSAGE("benchmark job failed");
    }
    TEST_ASSERT_NOT_NULL(report);
    return report;
}

TEST_CASE("thread benchmark: IPC round trips keep one message queued", "[thread][benchmark]")
{
    cJSON *report = run_benchmark("thread_ipc_benchmark.lua", TEST_BENCHMARK_ROUNDS);
    const cJSON *rows = cJSON_GetObjectItem(report, "value");
    TEST_ASSERT_EQUAL(TEST_BENCHMARK_ROWS, cJSON_GetArraySize(rows));
    const cJSON *row = NULL;
    cJSON_ArrayForEach(row, rows) {
        TEST_ASSERT_EQUAL(TEST_BENCHMARK_ROUNDS, cJSON_GetNumberValue(cJSON_GetObjectItem(row, "count")));
        TEST_ASSERT_EQUAL(1, cJSON_GetNumberValue(cJSON_GetObjectItem(row, "peak_queued")));
        const char *mode = cJSON_GetStringValue(cJSON_GetObjectItem(row, "mode"));
        TEST_ASSERT_NOT_NULL(mode);
        // Lua-facing endpoints reuse their backing storage across round trips.
        if (!strcmp(mode, "lua_to_lua") || !strcmp(mode, "c_to_lua")) {
            TEST_ASSERT_EQUAL(0, cJSON_GetNumberValue(cJSON_GetObjectItem(row, "backing_allocations")));
        }
    }
    cJSON_Delete(report);
}

TEST_CASE("thread benchmark: cancel requests wake a blocked child", "[thread][benchmark]")
{
    cJSON *report = run_benchmark("thread_ipc_cancel_latency.lua", TEST_CANCEL_SAMPLES);
    const cJSON *value = cJSON_GetObjectItem(report, "value");
    TEST_ASSERT_EQUAL(TEST_CANCEL_SAMPLES, cJSON_GetNumberValue(cJSON_GetObjectItem(value, "samples")));
    TEST_ASSERT_TRUE(cJSON_IsNumber(cJSON_GetObjectItem(value, "p99_us")));
    cJSON_Delete(report);
}
