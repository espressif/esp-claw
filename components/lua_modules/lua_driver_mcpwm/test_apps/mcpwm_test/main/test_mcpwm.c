/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_probe.h"
#include "claw_test_runner.h"
#include "lua_driver_mcpwm.h"
#include "lua_module_time.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; the probe samples the PWM pin through the GPIO matrix, so no jumper is needed.
#define MCPWM_TEST_PIN_A          4
#define MCPWM_TEST_PIN_B          5
#define MCPWM_TEST_HZ             1000
#define MCPWM_HOLD_MS             1500
#define MCPWM_WINDOW_MS           200
#define MCPWM_START_TIMEOUT_MS    1000
#define MCPWM_TOLERANCE_PERCENT   10
#define MCPWM_ARGS_BYTES          96

CLAW_TEST_LUA_EMBEDDED(mcpwm_api_coverage_lua);
CLAW_TEST_LUA_EMBEDDED(servo_sweep_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("mcpwm_api_coverage.lua", mcpwm_api_coverage_lua),
    CLAW_TEST_LUA_SCRIPT("servo_sweep.lua", servo_sweep_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "gpio:4"}, {.resource = "gpio:5"}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_mcpwm_register(runtime);
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
        .hw_resources = s_resources, .hw_resource_count = sizeof(s_resources) / sizeof(s_resources[0]),
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    claw_test_probe_stop();
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

TEST_CASE("mcpwm API validates arguments and manages handle lifetimes", "[mcpwm]")
{
    char args[MCPWM_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio_a\":%d,\"gpio_b\":%d}", MCPWM_TEST_PIN_A, MCPWM_TEST_PIN_B) < (int)sizeof(args));
    claw_test_lua_expect_file("mcpwm_api_coverage.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("mcpwm output frequency matches a PCNT probe", "[mcpwm]")
{
    claw_test_probe_start(MCPWM_TEST_PIN_A);
    char args[MCPWM_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"hz\":%d,\"hold_ms\":%d}", MCPWM_TEST_PIN_A, MCPWM_TEST_HZ, MCPWM_HOLD_MS) < (int)sizeof(args));
    claw_lua_job_id_t job;
    claw_test_lua_submit_code("local pwm = require('mcpwm').new({ gpio = args.pin, frequency_hz = args.hz })\n"
                              "pwm:start()\n"
                              "require('time').sleep_ms(args.hold_ms)\n"
                              "pwm:close()\n"
                              "return true", args, job);

    claw_test_probe_wait_signal(MCPWM_START_TIMEOUT_MS);
    TEST_ASSERT_UINT32_WITHIN(MCPWM_TEST_HZ * MCPWM_TOLERANCE_PERCENT / 100, MCPWM_TEST_HZ, claw_test_probe_measure_hz(MCPWM_WINDOW_MS));

    claw_test_lua_wait(job, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_EQUAL_MESSAGE(0, claw_test_probe_measure_hz(MCPWM_WINDOW_MS), "close must stop the output");
}

TEST_CASE("servo_sweep example drives a servo signal and releases it", "[mcpwm][example]")
{
    claw_test_probe_start(MCPWM_TEST_PIN_A);
    char args[MCPWM_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio\":%d,\"step\":45,\"step_delay_ms\":20,\"edge_hold_ms\":20}", MCPWM_TEST_PIN_A) <
                (int)sizeof(args));
    claw_test_lua_expect_file("servo_sweep.lua", args, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_GREATER_THAN(0, claw_test_probe_count());
    TEST_ASSERT_EQUAL_MESSAGE(0, claw_test_probe_measure_hz(MCPWM_WINDOW_MS), "the example must stop the output");
}
