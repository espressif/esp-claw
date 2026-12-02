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
#include "display_core.h"
#include "display_service.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_module_display.h"
#include "lua_module_system.h"
#include "lua_module_time.h"
#include "unity.h"

#define DISPLAY_PATH_BYTES      256
#define DISPLAY_DIR_MODE        0775
#define DISPLAY_JOB_TIMEOUT_MS  20000
#define DISPLAY_WAIT_SLACK_MS   1000
#define DISPLAY_STOP_TIMEOUT_MS 5000
#define DISPLAY_OPEN_POLLS      10000
#define DISPLAY_CAPTURE_SIZE    2
#define DISPLAY_RGB565_BITS     16
#define DISPLAY_RGB888_BITS     24

typedef struct {
    const char *name;
    const char *start;
    const char *end;
} display_script_t;

extern const char display_contract_start[] asm("_binary_display_contract_lua_start");
extern const char display_contract_end[] asm("_binary_display_contract_lua_end");
extern const char display_busy_start[] asm("_binary_display_busy_contract_lua_start");
extern const char display_busy_end[] asm("_binary_display_busy_contract_lua_end");

static const display_script_t s_scripts[] = {
    {"display_contract.lua", display_contract_start, display_contract_end},
    {"display_busy_contract.lua", display_busy_start, display_busy_end},
};

static const claw_execution_context_t s_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "test"};
static claw_lua_runtime_handle_t s_runtime;
static char s_dir[DISPLAY_PATH_BYTES];
static char s_results[DISPLAY_PATH_BYTES];

static void script_path(char *out, const char *name)
{
    TEST_ASSERT(snprintf(out, DISPLAY_PATH_BYTES, "%s/%s", s_dir, name) < DISPLAY_PATH_BYTES);
}

static void stage_script(const display_script_t *script)
{
    char path[DISPLAY_PATH_BYTES];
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
    TEST_ASSERT(snprintf(s_dir, sizeof(s_dir), "%s/display_test", root) < (int)sizeof(s_dir));
    TEST_ASSERT(snprintf(s_results, sizeof(s_results), "%s/lua_results", root) < (int)sizeof(s_results));
    TEST_ASSERT(mkdir(s_dir, DISPLAY_DIR_MODE) == 0 || errno == EEXIST);
    for (size_t i = 0; i < sizeof(s_scripts) / sizeof(s_scripts[0]); ++i) {
        stage_script(&s_scripts[i]);
    }
    const claw_lua_runtime_config_t config = {
        .max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 4096,
        .max_vm_bytes = 512 * 1024, .max_result_bytes = 65536, .max_inline_result_bytes = 4096,
        .log_bytes = 4096, .result_storage_bytes = 65536, .result_ttl_seconds = 60,
        .default_timeout_ms = DISPLAY_JOB_TIMEOUT_MS, .max_nested_depth = 4, .task_stack_bytes = 16384,
        .system_root = "/system", .data_root = root, .results_dir = s_results,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_display_register(s_runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_system_register(s_runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_time_register(s_runtime, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(s_runtime));
}

void claw_test_case_teardown(void)
{
    // Clear the handle first so a failing delete cannot leak into the next case.
    claw_lua_runtime_handle_t runtime = s_runtime;
    s_runtime = NULL;
    if (runtime) {
        claw_lua_runtime_stop(runtime, DISPLAY_STOP_TIMEOUT_MS);
        TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_delete(runtime));
    }
}

static void submit(const char *name, const char *args_json, claw_lua_job_id_t id)
{
    char path[DISPLAY_PATH_BYTES];
    script_path(path, name);
    const claw_lua_request_t request = {.path = path, .args_json = args_json};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(s_runtime, &request, &s_context, id));
}

static claw_lua_job_status_t wait_job(const char *label, const claw_lua_job_id_t id)
{
    claw_lua_job_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(s_runtime, id, &s_context, DISPLAY_JOB_TIMEOUT_MS + DISPLAY_WAIT_SLACK_MS, &snapshot));
    claw_lua_job_status_t status = snapshot.status;
    if (status != CLAW_LUA_JOB_DONE) {
        printf("%s: %s\n", label, snapshot.json);
    }
    claw_lua_runtime_snapshot_free(&snapshot);
    return status;
}

static claw_lua_job_status_t run_script(const char *name, const char *args_json)
{
    claw_lua_job_id_t id;
    submit(name, args_json, id);
    return wait_job(name, id);
}

static display_service_session_handle_t open_raw_session(void)
{
    display_service_session_handle_t session = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, display_service_open(&(display_service_session_config_t) {
        .owner_name = "display_test", .mode = DISPLAY_SERVICE_MODE_EXCLUSIVE_RAW,
    }, &session));
    return session;
}

TEST_CASE("display capture: presented frames become snapshots in either pixel format", "[display]")
{
    for (int format = DISPLAY_PIXEL_FORMAT_RGB565; format <= DISPLAY_PIXEL_FORMAT_RGB888; ++format) {
        for (uint8_t buffers = 1; buffers <= 2; ++buffers) {
            const display_config_t config = {
                .session = open_raw_session(),
                .info = {
                    .width = DISPLAY_CAPTURE_SIZE, .height = DISPLAY_CAPTURE_SIZE,
                    .bits_per_pixel = format == DISPLAY_PIXEL_FORMAT_RGB565 ? DISPLAY_RGB565_BITS : DISPLAY_RGB888_BITS
                },
                .pixel_format = format, .framebuffer_count = buffers,
            };
            display_handle_t screen;
            TEST_ASSERT_EQUAL(ESP_OK, display_create(&config, &screen));
            const uint8_t *pixels;
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, display_snapshot(screen, &pixels));
            TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, true, (display_color_t) {
                .r = 255, .a = 255
            }));
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, display_snapshot(screen, &pixels));
            bool updated = false;
            TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
            TEST_ASSERT_TRUE(updated);
            TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
            if (format == DISPLAY_PIXEL_FORMAT_RGB565) {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0x00, 0xf8
                }), pixels, 2);
            } else {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0x00, 0x00, 0xff
                }), pixels, 3);
            }
            TEST_ASSERT_EQUAL(ESP_OK, display_begin(screen, true, (display_color_t) {
                .g = 255, .a = 255
            }));
            TEST_ASSERT_EQUAL(ESP_OK, display_present(screen, false, &updated));
            TEST_ASSERT_TRUE(updated);
            TEST_ASSERT_EQUAL(ESP_OK, display_snapshot(screen, &pixels));
            if (format == DISPLAY_PIXEL_FORMAT_RGB565) {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0xe0, 0x07
                }), pixels, 2);
            } else {
                TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]) {
                    0x00, 0xff, 0x00
                }), pixels, 3);
            }
            TEST_ASSERT_EQUAL(ESP_OK, display_delete(screen));
            TEST_ASSERT_FALSE(display_service_has_exclusive_session());
        }
    }
}

TEST_CASE("display contract: drawing, dirty tracking and repeated open/close", "[display]")
{
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_script("display_contract.lua", "{\"cycles\":20}"));
}

TEST_CASE("display busy: one job owns the screen until it exits", "[display]")
{
    claw_lua_job_id_t holder;
    submit("display_busy_contract.lua", "{\"hold_ms\":1000}", holder);
    for (unsigned i = 0; i < DISPLAY_OPEN_POLLS && !display_service_has_exclusive_session(); ++i) {
        vTaskDelay(1);
    }
    TEST_ASSERT_TRUE(display_service_has_exclusive_session());
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, run_script("display_busy_contract.lua", "{\"expect_busy\":true}"));
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, wait_job("holder", holder));
    // A job that fails while holding the screen must release it on exit.
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_FAILED, run_script("display_busy_contract.lua", "{\"exit_without_close\":true,\"raise_error\":true}"));
    TEST_ASSERT_FALSE(display_service_has_exclusive_session());
}
