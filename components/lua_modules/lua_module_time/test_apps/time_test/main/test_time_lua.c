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
#include "lua_module_time.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(time_basic_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("time_basic.lua", time_basic_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_time_register(runtime, NULL);
}

// Native time sync cases need no runtime, so Lua cases start the fixture themselves.
void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("time Lua module sleeps, ticks periodically and validates arguments", "[time]")
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
    };
    claw_test_lua_begin(&config);
    claw_test_lua_expect_file("time_basic.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("time.sleep_ms cancels promptly on job cancel", "[time]")
{
    const claw_test_lua_config_t config = {
        .install = install,
    };
    claw_test_lua_begin(&config);

    claw_lua_job_id_t job_id = {0};
    claw_test_lua_submit_code("local time = require('time'); time.sleep_ms(5000)", NULL, job_id);
    vTaskDelay(pdMS_TO_TICKS(30));

    int64_t t0 = esp_timer_get_time();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(claw_test_lua_runtime(), CLAW_LUA_JOB_BY_ID, job_id, claw_test_lua_context(), NULL));
    claw_test_lua_wait(job_id, CLAW_LUA_JOB_STOPPED, NULL);
    int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
    TEST_ASSERT_LESS_THAN_INT(200, (int)elapsed_ms);
}
