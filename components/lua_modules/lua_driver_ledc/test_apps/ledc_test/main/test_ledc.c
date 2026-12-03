/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "claw_test_probe.h"
#include "lua_driver_ledc.h"
#include "lua_module_time.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; the probe samples the PWM pin through the GPIO matrix, so no jumper is needed.
#define LEDC_TEST_PIN_A        4
#define LEDC_TEST_PIN_B        5
#define LEDC_UNREGISTERED_PIN  6
#define LEDC_TEST_HZ           1000
#define LEDC_HOLD_MS           1500
#define LEDC_WINDOW_MS         200
#define LEDC_LATCH_MS          10
#define LEDC_TOLERANCE_PERCENT 10
#define LEDC_START_TIMEOUT_MS  1000
#define LEDC_ARGS_BYTES        128

CLAW_TEST_LUA_EMBEDDED(ledc_resources_lua);
CLAW_TEST_LUA_EMBEDDED(ledc_fade_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("ledc_resources.lua", ledc_resources_lua),
    CLAW_TEST_LUA_SCRIPT("ledc_fade.lua", ledc_fade_lua),
};

// One timer and two channels, so sharing and exhaustion are both reachable.
static const claw_hw_resource_config_t s_resources[] = {
    {.resource = "gpio:4"}, {.resource = "gpio:5"}, {.resource = "ledc_timer:0:0"}, {.resource = "ledc_channel:0:0"}, {.resource = "ledc_channel:0:1"},
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_ledc_register(runtime);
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

TEST_CASE("ledc output frequency matches a PCNT probe", "[ledc]")
{
    claw_test_probe_start(LEDC_TEST_PIN_A);
    char args[LEDC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"hz\":%d,\"hold_ms\":%d}", LEDC_TEST_PIN_A, LEDC_TEST_HZ, LEDC_HOLD_MS) < (int)sizeof(args));
    claw_lua_job_id_t job;
    claw_test_lua_submit_code("local pwm = require('ledc').new({ gpio = args.pin, frequency_hz = args.hz })\n"
                              "pwm:start()\n"
                              "require('time').sleep_ms(args.hold_ms)\n"
                              "pwm:close()\n"
                              "return true", args, job);

    claw_test_probe_wait_signal(LEDC_START_TIMEOUT_MS);
    TEST_ASSERT_UINT32_WITHIN(LEDC_TEST_HZ * LEDC_TOLERANCE_PERCENT / 100, LEDC_TEST_HZ, claw_test_probe_measure_hz(LEDC_WINDOW_MS));

    claw_test_lua_wait(job, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_EQUAL_MESSAGE(0, claw_test_probe_measure_hz(LEDC_WINDOW_MS), "close must stop the output");
}

TEST_CASE("ledc handles share timers and use only registered resources", "[ledc]")
{
    char args[LEDC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin_a\":%d,\"pin_b\":%d,\"unregistered_pin\":%d,\"hz\":%d,\"latch_ms\":%d}", LEDC_TEST_PIN_A,
                         LEDC_TEST_PIN_B, LEDC_UNREGISTERED_PIN, LEDC_TEST_HZ, LEDC_LATCH_MS) < (int)sizeof(args));
    claw_test_lua_expect_file("ledc_resources.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("ledc_fade example drives PWM and releases the channel", "[ledc][example]")
{
    claw_test_probe_start(LEDC_TEST_PIN_A);
    char args[LEDC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio\":%d,\"frequency_hz\":%d,\"cycles\":1,\"steps\":5,\"step_ms\":20}", LEDC_TEST_PIN_A,
                         LEDC_TEST_HZ) < (int)sizeof(args));
    claw_test_lua_expect_file("ledc_fade.lua", args, CLAW_LUA_JOB_DONE, "\"cycles\":1");
    TEST_ASSERT_GREATER_THAN(0, claw_test_probe_count());
    TEST_ASSERT_EQUAL_MESSAGE(0, claw_test_probe_measure_hz(LEDC_WINDOW_MS), "the example must stop the output");
}
