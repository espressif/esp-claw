/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_driver_mcpwm.h"
#include "lua_driver_pcnt.h"
#include "lua_module_time.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; PCNT samples the PWM pin through the GPIO matrix, so no jumper is needed.
#define MCPWM_TEST_PIN_A          4
#define MCPWM_TEST_PIN_B          5
#define MCPWM_TEST_HZ             1000
#define MCPWM_WINDOW_MS           200
#define MCPWM_TOLERANCE_PERCENT   10
#define MCPWM_ARGS_BYTES          128
#define MCPWM_PATH_BYTES          128

CLAW_TEST_LUA_EMBEDDED(mcpwm_api_coverage_lua);
CLAW_TEST_LUA_EMBEDDED(servo_sweep_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("mcpwm_api_coverage.lua", mcpwm_api_coverage_lua),
    CLAW_TEST_LUA_SCRIPT("servo_sweep.lua", servo_sweep_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "gpio:4", .policy = CLAW_HW_SHARED}, {.resource = "gpio:5"}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_mcpwm_register(runtime);
    if (err == ESP_OK) {
        err = lua_driver_pcnt_register(runtime);
    }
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
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("mcpwm API validates arguments and manages handle lifetimes", "[mcpwm]")
{
    char args[MCPWM_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio_a\":%d,\"gpio_b\":%d}", MCPWM_TEST_PIN_A, MCPWM_TEST_PIN_B) < (int)sizeof(args));
    claw_test_lua_expect_file("mcpwm_api_coverage.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("mcpwm output frequency matches PCNT on the same pin", "[mcpwm]")
{
    char args[MCPWM_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"hz\":%d,\"window_ms\":%d,\"tolerance_percent\":%d}", MCPWM_TEST_PIN_A, MCPWM_TEST_HZ,
                         MCPWM_WINDOW_MS, MCPWM_TOLERANCE_PERCENT) < (int)sizeof(args));
    claw_test_lua_expect_code("local probe = require('pcnt').new({edge_gpio = args.pin})\n"
                              "probe:start()\n"
                              "local function measure_hz()\n"
                              "    probe:clear()\n"
                              "    require('time').sleep_ms(args.window_ms)\n"
                              "    return probe:get_count() * 1000 // args.window_ms\n"
                              "end\n"
                              "local pwm = require('mcpwm').new({gpio = args.pin, frequency_hz = args.hz})\n"
                              "pwm:start()\n"
                              "local hz = measure_hz()\n"
                              "pwm:close()\n"
                              "local idle_hz = measure_hz()\n"
                              "probe:close()\n"
                              "assert(math.abs(hz - args.hz) <= args.hz * args.tolerance_percent // 100, 'measured ' .. hz .. ' Hz')\n"
                              "assert(idle_hz == 0, 'close must stop the output')\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("servo_sweep example drives a servo signal and releases it", "[mcpwm][example]")
{
    char path[MCPWM_PATH_BYTES], args[MCPWM_ARGS_BYTES + MCPWM_PATH_BYTES];
    claw_test_lua_path("servo_sweep.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"path\":\"%s\",\"gpio\":%d,\"step\":45,\"step_delay_ms\":20,\"edge_hold_ms\":20,\"window_ms\":%d}", path,
                         MCPWM_TEST_PIN_A, MCPWM_WINDOW_MS) < (int)sizeof(args));
    // PCNT counts on the pin the example drives; the example must leave it idle when it returns.
    claw_test_lua_expect_code("local probe = require('pcnt').new({edge_gpio = args.gpio})\n"
                              "probe:start()\n"
                              "local result = dofile(args.path)\n"
                              "local edges = probe:get_count()\n"
                              "probe:clear()\n"
                              "require('time').sleep_ms(args.window_ms)\n"
                              "local idle = probe:get_count()\n"
                              "probe:close()\n"
                              "assert(edges > 0, 'the example produced no edges')\n"
                              "assert(idle == 0, 'the example must stop the output')\n"
                              "return result", args, CLAW_LUA_JOB_DONE, NULL);
}
