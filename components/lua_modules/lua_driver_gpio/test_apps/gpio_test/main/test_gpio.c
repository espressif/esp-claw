/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_driver_gpio.h"
#include "lua_module_runtime.h"
#include "lua_module_time.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; the cases only drive them through internal readback.
#define GPIO_TEST_PIN      4
#define GPIO_TEST_PIN_KEY  "gpio:4"
#define GPIO_INVALID_PIN   99
#define GPIO_HOLD_MS       2000
#define GPIO_POLLS         100
#define GPIO_POLL_MS       10
#define GPIO_ARGS_BYTES    96

CLAW_TEST_LUA_EMBEDDED(gpio_readback_lua);
CLAW_TEST_LUA_EMBEDDED(gpio_basic_lua);
CLAW_TEST_LUA_EMBEDDED(gpio_contender_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("gpio_readback.lua", gpio_readback_lua),
    CLAW_TEST_LUA_SCRIPT("gpio_contender.lua", gpio_contender_lua),
    CLAW_TEST_LUA_SCRIPT("gpio_basic.lua", gpio_basic_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = GPIO_TEST_PIN_KEY}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_gpio_register(runtime);
    if (err == ESP_OK) {
        err = lua_module_runtime_register(runtime);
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

TEST_CASE("gpio input_output pins read back their level and reject bad arguments", "[gpio]")
{
    char args[GPIO_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"invalid_pin\":%d}", GPIO_TEST_PIN, GPIO_INVALID_PIN) < (int)sizeof(args));
    claw_test_lua_expect_file("gpio_readback.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("gpio pins stay owned by a job until it exits", "[gpio]")
{
    char args[GPIO_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"hold_ms\":%d}", GPIO_TEST_PIN, GPIO_HOLD_MS) < (int)sizeof(args));
    claw_lua_job_id_t holder;
    claw_test_lua_submit_code("local gpio = require('gpio')\n"
                              "gpio.set_direction(args.pin, 'output')\n"
                              "require('time').sleep_ms(args.hold_ms)\n"
                              "return true", args, holder);

    char contender_args[GPIO_ARGS_BYTES];
    TEST_ASSERT(snprintf(contender_args, sizeof(contender_args), "{\"pin\":%d,\"polls\":%d,\"poll_ms\":%d}", GPIO_TEST_PIN,
                         GPIO_POLLS, GPIO_POLL_MS) < (int)sizeof(contender_args));
    claw_test_lua_expect_file("gpio_contender.lua", contender_args, CLAW_LUA_JOB_DONE, NULL);

    // The holder never calls close; job exit must release the pin.
    claw_test_lua_wait(holder, CLAW_LUA_JOB_DONE, NULL);
    claw_test_lua_expect_code("local gpio = require('gpio')\n"
                              "gpio.set_direction(args.pin, 'input')\n"
                              "gpio.close(args.pin)\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("gpio_basic example drives and reads back a pin", "[gpio][example]")
{
    char args[GPIO_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio\":%d,\"count\":1,\"interval_ms\":10}", GPIO_TEST_PIN) < (int)sizeof(args));
    claw_test_lua_expect_file("gpio_basic.lua", args, CLAW_LUA_JOB_DONE, NULL);
}
