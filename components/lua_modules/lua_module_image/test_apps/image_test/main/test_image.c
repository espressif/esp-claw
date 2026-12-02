/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_lua_runtime.h"
#include "claw_test_runner.h"
#include "frame_probe.h"
#include "lua_image.h"
#include "lua_module_thread.h"
#include "sdkconfig.h"
#include "unity.h"

#define IMAGE_PATH_BYTES      256
#define IMAGE_ARGS_BYTES      (IMAGE_PATH_BYTES + 32)
#define IMAGE_DIR_MODE        0775
#define IMAGE_JOB_TIMEOUT_MS  10000
#define IMAGE_WAIT_SLACK_MS   1000
#define IMAGE_STOP_TIMEOUT_MS 3000
#if CONFIG_IDF_TARGET_LINUX
#define IMAGE_JPEG_ARGS "{\"codec\":false}"
#else
#define IMAGE_JPEG_ARGS "{\"codec\":true}"
#endif

typedef struct {
    const char *name;
    const char *start;
    const char *end;
} image_script_t;

extern const char frame_transfer_start[] asm("_binary_frame_transfer_lua_start");
extern const char frame_transfer_end[] asm("_binary_frame_transfer_lua_end");
extern const char frame_transform_start[] asm("_binary_frame_transform_lua_start");
extern const char frame_transform_end[] asm("_binary_frame_transform_lua_end");
extern const char jpeg_codec_start[] asm("_binary_jpeg_codec_lua_start");
extern const char jpeg_codec_end[] asm("_binary_jpeg_codec_lua_end");

static const image_script_t s_scripts[] = {
    {"frame_transfer.lua", frame_transfer_start, frame_transfer_end},
    {"frame_transform.lua", frame_transform_start, frame_transform_end},
    {"jpeg_codec.lua", jpeg_codec_start, jpeg_codec_end},
};

static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test"};
static claw_lua_runtime_handle_t s_runtime;
static char s_dir[IMAGE_PATH_BYTES];
static char s_results[IMAGE_PATH_BYTES];

static void script_path(char *out, const char *name)
{
    TEST_ASSERT(snprintf(out, IMAGE_PATH_BYTES, "%s/%s", s_dir, name) < IMAGE_PATH_BYTES);
}

static void stage_script(const image_script_t *script)
{
    char path[IMAGE_PATH_BYTES];
    script_path(path, script->name);
    // EMBED_TXTFILES appends a NUL that must not reach the Lua loader.
    size_t length = (size_t)(script->end - script->start);
    length -= length && !script->start[length - 1];
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    size_t written = fwrite(script->start, 1, length, file);
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(length, written);
}

void claw_test_case_setup(void)
{
    const char *root = claw_test_runner_root();
    TEST_ASSERT(snprintf(s_dir, sizeof(s_dir), "%s/image_test", root) < (int)sizeof(s_dir));
    TEST_ASSERT(snprintf(s_results, sizeof(s_results), "%s/lua_results", root) < (int)sizeof(s_results));
    TEST_ASSERT(mkdir(s_dir, IMAGE_DIR_MODE) == 0 || errno == EEXIST);
    for (size_t i = 0; i < sizeof(s_scripts) / sizeof(s_scripts[0]); ++i) {
        stage_script(&s_scripts[i]);
    }
    const claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 4096,
        .max_vm_bytes = 512 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 4096,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = IMAGE_JOB_TIMEOUT_MS, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = root, .results_dir = s_results,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_image_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_register_module(s_runtime, "frame_probe", frame_probe_open, NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_thread_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
}

void claw_test_case_teardown(void)
{
    // Clear the handle first so a failing delete cannot leak into the next case.
    claw_lua_runtime_handle_t runtime = s_runtime;
    s_runtime = NULL;
    if (runtime) {
        claw_lua_runtime_stop(runtime, IMAGE_STOP_TIMEOUT_MS);
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    }
}

static void run_script(const char *name, const char *args_json)
{
    char path[IMAGE_PATH_BYTES];
    script_path(path, name);
    const claw_lua_request_t request = {
        .path = path, .args_json = args_json, .timeout_ms = IMAGE_JOB_TIMEOUT_MS, .timeout_set = true
    };
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, &request, &s_context, id));
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, id, &s_context, IMAGE_JOB_TIMEOUT_MS + IMAGE_WAIT_SLACK_MS, &snapshot));
    claw_lua_job_status_t status = snapshot.status;
    if (status != CLAW_LUA_JOB_DONE) {
        printf("%s: %s\n", name, snapshot.json);
    }
    claw_lua_runtime_snapshot_free(&snapshot);
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, status);
}

TEST_CASE("image frames move between jobs without copying their storage", "[image]")
{
    char path[IMAGE_PATH_BYTES], args[IMAGE_ARGS_BYTES];
    script_path(path, "frame_transfer.lua");
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"script\":\"%s\"}", path) < (int)sizeof(args));
    run_script("frame_transfer.lua", args);
}

TEST_CASE("image crop and rotate match a reference and convert on request", "[image]")
{
    run_script("frame_transform.lua", NULL);
}

TEST_CASE("image JPEG round-trips with the codec and fails cleanly without it", "[image][jpeg]")
{
    run_script("jpeg_codec.lua", IMAGE_JPEG_ARGS);
}
