/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_probe.h"
#include "claw_test_runner.h"
#include "lua_module_led_strip.h"
#include "lua_module_time.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; the probe samples the data pin through the GPIO matrix, so no strip is needed.
#define LED_STRIP_TEST_PIN         4
#define LED_STRIP_UNREGISTERED_PIN 5
#define LED_STRIP_TEST_LEDS        3
#define LED_STRIP_BITS_PER_LED     24
#define LED_STRIP_FRAMES           2
#define LED_STRIP_ARGS_BYTES       96

CLAW_TEST_LUA_EMBEDDED(led_strip_frames_lua);
CLAW_TEST_LUA_EMBEDDED(led_strip_rainbow_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("led_strip_frames.lua", led_strip_frames_lua),
    CLAW_TEST_LUA_SCRIPT("led_strip_rainbow.lua", led_strip_rainbow_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "gpio:4"}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_led_strip_register(runtime);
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

TEST_CASE("led_strip sends one pulse per bit for every frame", "[led_strip]")
{
    claw_test_probe_start(LED_STRIP_TEST_PIN);
    char args[LED_STRIP_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"unregistered_pin\":%d,\"leds\":%d}", LED_STRIP_TEST_PIN, LED_STRIP_UNREGISTERED_PIN,
                         LED_STRIP_TEST_LEDS) < (int)sizeof(args));
    // Creating the RMT channel glitches the pin; measure that overhead instead of assuming it.
    claw_test_lua_expect_code("require('led_strip').new(args.pin, args.leds):close() return true", args, CLAW_LUA_JOB_DONE, NULL);
    const int overhead = claw_test_probe_count();
    claw_test_lua_expect_file("led_strip_frames.lua", args, CLAW_LUA_JOB_DONE, NULL);
    // WS2812 encodes every bit, zero or one, as a single high pulse.
    TEST_ASSERT_EQUAL(LED_STRIP_FRAMES * LED_STRIP_TEST_LEDS * LED_STRIP_BITS_PER_LED, claw_test_probe_count() - 2 * overhead);
}

TEST_CASE("led_strip_rainbow example animates a strip", "[led_strip][example]")
{
    claw_test_probe_start(LED_STRIP_TEST_PIN);
    char args[LED_STRIP_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio\":%d,\"led_count\":%d}", LED_STRIP_TEST_PIN, LED_STRIP_TEST_LEDS) < (int)sizeof(args));
    claw_test_lua_expect_file("led_strip_rainbow.lua", args, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_GREATER_THAN(0, claw_test_probe_count());
}
