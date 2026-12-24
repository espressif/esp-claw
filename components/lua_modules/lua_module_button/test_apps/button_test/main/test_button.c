/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_module_button.h"
#include "lua_module_json.h"
#include "lua_module_time.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(button_gestures_lua);
CLAW_TEST_LUA_EMBEDDED(button_watch_isolation_lua);
CLAW_TEST_LUA_EMBEDDED(button_backpressure_lua);
CLAW_TEST_LUA_EMBEDDED(button_errors_lifecycle_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("button_gestures.lua", button_gestures_lua),
    CLAW_TEST_LUA_SCRIPT("button_watch_isolation.lua", button_watch_isolation_lua),
    CLAW_TEST_LUA_SCRIPT("button_backpressure.lua", button_backpressure_lua),
    CLAW_TEST_LUA_SCRIPT("button_errors_lifecycle.lua", button_errors_lifecycle_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_button_register(runtime);
    if (err != ESP_OK) {
        return err;
    }
    err = lua_module_time_register(runtime, NULL);
    if (err != ESP_OK) {
        return err;
    }
    return lua_module_json_register(runtime);
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install,
        .job_timeout_ms = 10000,
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("button gestures, multiple_click, multi-tier long_press, and set_timing", "[button]")
{
    claw_test_lua_expect_file("button_gestures.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("button independent watchers isolate wait.any wakeups", "[button]")
{
    claw_test_lua_expect_file("button_watch_isolation.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("button watcher backpressure coalesces hold and preserves terminal events", "[button]")
{
    claw_test_lua_expect_file("button_backpressure.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("button error contract and resource lifecycle cleanup", "[button]")
{
    claw_test_lua_expect_file("button_errors_lifecycle.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("button wait cancels promptly on job cancel", "[button]")
{
    claw_lua_job_id_t job_id = { 0 };
    claw_test_lua_submit_code(
        "local button = require('button')\n"
        "local btn <close> = assert(button.open({ type = 'mock', name = 'cancel_key' }))\n"
        "btn:wait(5000)",
        NULL, job_id);
    vTaskDelay(pdMS_TO_TICKS(40));

    int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(claw_test_lua_runtime(), CLAW_LUA_JOB_BY_ID, job_id, claw_test_lua_context(), NULL));
    claw_test_lua_wait(job_id, CLAW_LUA_JOB_STOPPED, NULL);
    int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
    TEST_ASSERT_LESS_THAN_INT(200, (int)elapsed_ms);
}
