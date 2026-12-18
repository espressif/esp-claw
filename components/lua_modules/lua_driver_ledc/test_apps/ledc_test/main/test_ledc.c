/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "driver/gpio.h"
#include "lua_driver_ledc.h"
#include "lua_driver_pcnt.h"
#include "lua_module_time.h"
#include "soc/soc_caps.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; PCNT samples the PWM pin through the GPIO matrix, so no jumper is needed.
#define LEDC_TEST_PIN_A        4
#define LEDC_TEST_PIN_B        5
#define LEDC_UNREGISTERED_PIN  6
#define LEDC_TEST_HZ           1000
#define LEDC_WINDOW_MS         200
#define LEDC_LATCH_MS          10
#define LEDC_TOLERANCE_PERCENT 10
#define LEDC_ARGS_BYTES        160
#define LEDC_PATH_BYTES        128

CLAW_TEST_LUA_EMBEDDED(ledc_resources_lua);
#if SOC_PCNT_SUPPORTED
CLAW_TEST_LUA_EMBEDDED(ledc_fade_lua);
#endif

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("ledc_resources.lua", ledc_resources_lua),
#if SOC_PCNT_SUPPORTED
    CLAW_TEST_LUA_SCRIPT("ledc_fade.lua", ledc_fade_lua),
#endif
};

// One timer and two channels, so sharing and exhaustion are both reachable.
static const claw_hw_resource_config_t s_resources[] = {
    {.resource = "gpio:4", .policy = CLAW_HW_SHARED}, {.resource = "gpio:5"}, {.resource = "ledc_timer:0:0"}, {.resource = "ledc_channel:0:0"}, {.resource = "ledc_channel:0:1"},
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_ledc_register(runtime);
    if (err == ESP_OK) {
        err = lua_driver_pcnt_register(runtime);
    }
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

void claw_test_case_setup(void)
{
    /* Keep the loopback pin pulled down so high-Z after pwm:close() does not catch floating noise. */
    TEST_ASSERT_EQUAL(ESP_OK, gpio_set_pull_mode(LEDC_TEST_PIN_A, GPIO_PULLDOWN_ONLY));
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
        .hw_resources = s_resources, .hw_resource_count = sizeof(s_resources) / sizeof(s_resources[0]),
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    gpio_pulldown_dis(LEDC_TEST_PIN_A);
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

#if SOC_PCNT_SUPPORTED
TEST_CASE("ledc output frequency matches PCNT on the same pin", "[ledc]")
{
    char args[LEDC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"hz\":%d,\"window_ms\":%d,\"tolerance_percent\":%d}", LEDC_TEST_PIN_A, LEDC_TEST_HZ,
                         LEDC_WINDOW_MS, LEDC_TOLERANCE_PERCENT) < (int)sizeof(args));
    claw_test_lua_expect_code("local probe = require('pcnt').new({edge_gpio = args.pin})\n"
                              "probe:start()\n"
                              "local function measure_hz()\n"
                              "    probe:clear()\n"
                              "    require('time').sleep_ms(args.window_ms)\n"
                              "    return probe:get_count() * 1000 // args.window_ms\n"
                              "end\n"
                              "local pwm = require('ledc').new({gpio = args.pin, frequency_hz = args.hz})\n"
                              "pwm:start()\n"
                              "local hz = measure_hz()\n"
                              "pwm:close()\n"
                              "local idle_hz = measure_hz()\n"
                              "probe:close()\n"
                              "assert(math.abs(hz - args.hz) <= args.hz * args.tolerance_percent // 100, 'measured ' .. hz .. ' Hz')\n"
                              "assert(idle_hz == 0, 'close must stop the output, got ' .. idle_hz .. ' Hz')\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
}
#endif

TEST_CASE("ledc handles share timers and use only registered resources", "[ledc]")
{
    char args[LEDC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin_a\":%d,\"pin_b\":%d,\"unregistered_pin\":%d,\"hz\":%d,\"latch_ms\":%d}", LEDC_TEST_PIN_A,
                         LEDC_TEST_PIN_B, LEDC_UNREGISTERED_PIN, LEDC_TEST_HZ, LEDC_LATCH_MS) < (int)sizeof(args));
    claw_test_lua_expect_file("ledc_resources.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

#if SOC_PCNT_SUPPORTED
TEST_CASE("ledc_fade example drives PWM and releases the channel", "[ledc][example]")
{
    char path[LEDC_PATH_BYTES], args[LEDC_ARGS_BYTES + LEDC_PATH_BYTES];
    claw_test_lua_path("ledc_fade.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"path\":\"%s\",\"gpio\":%d,\"frequency_hz\":%d,\"cycles\":1,\"steps\":5,\"step_ms\":20,\"window_ms\":%d}",
                         path, LEDC_TEST_PIN_A, LEDC_TEST_HZ, LEDC_WINDOW_MS) < (int)sizeof(args));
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
                              "assert(idle == 0, 'the example must stop the output, got ' .. idle)\n"
                              "return result", args, CLAW_LUA_JOB_DONE, "\"cycles\":1");
}
#endif
