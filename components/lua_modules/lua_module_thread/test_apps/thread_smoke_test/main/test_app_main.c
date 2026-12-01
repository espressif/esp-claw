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
#include <stdlib.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "lua_module_time.h"
#include "lua_module_thread.h"
#include "thread_test_isr.h"
#include "unity.h"
#include "unity_test_runner.h"
#include "wear_levelling.h"

#define TEST_FATFS_BASE_PATH       "/fatfs"
#define TEST_FATFS_PARTITION_LABEL "storage"
#define TEST_LUA_BASE_DIR          TEST_FATFS_BASE_PATH "/scripts"
#define TEST_THREAD_DIR            TEST_FATFS_BASE_PATH "/thread_test"
#define TEST_HARNESS_PATH          TEST_THREAD_DIR "/harness.lua"
#define TEST_OUTPUT_SIZE           4096

static const char *TAG = "thread_test_app";
static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;
static claw_lua_runtime_handle_t s_runtime;
static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test"};

extern const uint8_t lua_blocking_recv_lua_start[] asm("_binary_blocking_recv_lua_start");
extern const uint8_t lua_blocking_recv_lua_end[] asm("_binary_blocking_recv_lua_end");
extern const uint8_t lua_child_a_lua_start[] asm("_binary_child_a_lua_start");
extern const uint8_t lua_child_a_lua_end[] asm("_binary_child_a_lua_end");
extern const uint8_t lua_child_b_lua_start[] asm("_binary_child_b_lua_start");
extern const uint8_t lua_child_b_lua_end[] asm("_binary_child_b_lua_end");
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

typedef struct {
    const char *path;
    const uint8_t *start;
    const uint8_t *end;
} test_lua_asset_t;

static const test_lua_asset_t s_lua_assets[] = {
    { TEST_THREAD_DIR "/blocking_recv.lua", lua_blocking_recv_lua_start, lua_blocking_recv_lua_end },
    { TEST_THREAD_DIR "/child_a.lua", lua_child_a_lua_start, lua_child_a_lua_end },
    { TEST_THREAD_DIR "/child_b.lua", lua_child_b_lua_start, lua_child_b_lua_end },
    { TEST_THREAD_DIR "/consumer.lua", lua_consumer_lua_start, lua_consumer_lua_end },
    { TEST_THREAD_DIR "/echo_child.lua", lua_echo_child_lua_start, lua_echo_child_lua_end },
    { TEST_THREAD_DIR "/harness.lua", lua_harness_lua_start, lua_harness_lua_end },
    { TEST_THREAD_DIR "/lock_holder.lua", lua_lock_holder_lua_start, lua_lock_holder_lua_end },
    { TEST_THREAD_DIR "/lock_waiter.lua", lua_lock_waiter_lua_start, lua_lock_waiter_lua_end },
    { TEST_THREAD_DIR "/producer.lua", lua_producer_lua_start, lua_producer_lua_end },
    { TEST_THREAD_DIR "/sync_echo.lua", lua_sync_echo_lua_start, lua_sync_echo_lua_end },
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

    if (!asset || !asset->path || !asset->start || !asset->end || asset->end < asset->start) {
        return ESP_ERR_INVALID_ARG;
    }

    size = (size_t)(asset->end - asset->start);
    if (size > 0 && asset->start[size - 1] == '\0') {
        size--;
    }

    file = fopen(asset->path, "wb");
    if (!file) {
        ESP_LOGE(TAG, "open failed: path=%s errno=%d", asset->path, errno);
        return ESP_FAIL;
    }
    size_t written = fwrite(asset->start, 1, size, file);
    if (written != size) {
        fclose(file);
        ESP_LOGE(TAG,
                 "write failed: path=%s written=%u size=%u errno=%d",
                 asset->path,
                 (unsigned)written,
                 (unsigned)size,
                 errno);
        return ESP_FAIL;
    }
    if (fclose(file) != 0) {
        ESP_LOGE(TAG, "close failed: path=%s errno=%d", asset->path, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t prepare_lua_scripts(void)
{
    esp_err_t err = ensure_dir(TEST_LUA_BASE_DIR);
    if (err != ESP_OK) {
        return err;
    }
    err = ensure_dir(TEST_THREAD_DIR);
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

static esp_err_t init_fatfs(void)
{
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 12,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    esp_err_t err;

    err = esp_vfs_fat_spiflash_mount_rw_wl(TEST_FATFS_BASE_PATH,
                                           TEST_FATFS_PARTITION_LABEL,
                                           &mount_config,
                                           &s_wl_handle);
    if (err != ESP_OK) {
        return err;
    }

    return esp_vfs_fat_spiflash_format_cfg_rw_wl(TEST_FATFS_BASE_PATH,
                                                 TEST_FATFS_PARTITION_LABEL,
                                                 &mount_config);
}

static esp_err_t init_lua_runtime(void)
{
    static const claw_lua_runtime_config_t config = {
        .max_jobs = 16, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536,
        .max_vm_bytes = 512 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 4096,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = 10000, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = TEST_FATFS_BASE_PATH, .results_dir = TEST_FATFS_BASE_PATH "/lua_results",
    };
    esp_err_t err = claw_lua_runtime_create(&config, &s_runtime);
    if (err != ESP_OK) {
        return err;
    }
    err = lua_module_thread_register(s_runtime);
    if (err == ESP_OK) {
        err = lua_module_time_register(s_runtime, NULL);
    }
    return err == ESP_OK ? claw_lua_runtime_start(s_runtime) : err;
}

static void run_lua_case(const char *case_name, uint32_t timeout_ms, const char *expected)
{
    char *args_json = NULL;
    TEST_ASSERT_TRUE(asprintf(&args_json, "{\"case\":\"%s\",\"base\":\"%s\"}", case_name, TEST_THREAD_DIR) > 0);
    claw_lua_request_t request = {.path = TEST_HARNESS_PATH, .args_json = args_json, .timeout_ms = timeout_ms, .timeout_set = true};
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_runtime_submit(s_runtime, &request, &s_context, id);
    free(args_json);
    TEST_ASSERT_EQUAL(ESP_OK, err);
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, id, &s_context, timeout_ms + 1000, &snapshot));
    printf("Lua case '%s': %s\n", case_name, snapshot.json);
    claw_lua_job_status_t status = snapshot.status;
    claw_lua_runtime_snapshot_free(&snapshot);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, status);
    char *tail = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_tail(s_runtime, id, &s_context, 0, TEST_OUTPUT_SIZE, &tail));
    bool matched = !expected || strstr(tail, expected) != NULL;
    printf("%s\n", tail);
    claw_lua_runtime_buffer_free(tail);
    TEST_ASSERT_TRUE(matched);
}

void setUp(void)
{
}

void tearDown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_stop(s_runtime, 3000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
    run_lua_case("cleanup_all", 5000, "cleanup_all ok");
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

TEST_CASE("hardware timer interrupt wakes the Lua owner", "[thread][ipc]")
{
    thread_test_isr_result_t result;
    TEST_ASSERT_EQUAL(ESP_OK, thread_test_isr(s_runtime, &s_context, &result));
    TEST_ASSERT_EQUAL_UINT(THREAD_TEST_ISR_SAMPLES, result.alarms);
    TEST_ASSERT_EQUAL_UINT(THREAD_TEST_ISR_SAMPLES, result.in_isr);
    TEST_ASSERT_EQUAL_UINT(THREAD_TEST_ISR_SAMPLES, result.lua_wakeups);
}

TEST_CASE("thread functional: run passes args and captures output", "[thread][functional]")
{
    run_lua_case("run_args", 5000, "run_args ok");
}

TEST_CASE("thread flow: parent creates children and completes queue sem lock handoff", "[thread][flow]")
{
    run_lua_case("full_flow", 10000, "full_flow ok");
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

void app_main(void)
{
    ESP_ERROR_CHECK(init_fatfs());
    ESP_ERROR_CHECK(prepare_lua_scripts());
    ESP_ERROR_CHECK(init_lua_runtime());
    unity_run_menu();
}
