/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_led_strip.h"
#include "lua_driver_pcnt.h"
#include "lua_module_time.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; PCNT samples the data pin through the GPIO matrix, so no strip is needed.
#define LED_STRIP_TEST_PIN         4
#define LED_STRIP_UNREGISTERED_PIN 5
#define LED_STRIP_TEST_LEDS        3
#define LED_STRIP_BITS_PER_LED     24
#define LED_STRIP_FRAMES           2
#define LED_STRIP_ARGS_BYTES       128
#define LED_STRIP_PATH_BYTES       128
#define LED_STRIP_IDLE_MS          50

CLAW_TEST_LUA_EMBEDDED(led_strip_frames_lua);
CLAW_TEST_LUA_EMBEDDED(led_strip_rainbow_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("led_strip_frames.lua", led_strip_frames_lua),
    CLAW_TEST_LUA_SCRIPT("led_strip_rainbow.lua", led_strip_rainbow_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "gpio:4", .policy = CLAW_HW_SHARED}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_led_strip_register(runtime);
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

TEST_CASE("led_strip sends one pulse per bit for every frame", "[led_strip]")
{
    char path[LED_STRIP_PATH_BYTES], args[LED_STRIP_ARGS_BYTES + LED_STRIP_PATH_BYTES];
    claw_test_lua_path("led_strip_frames.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"path\":\"%s\",\"pin\":%d,\"unregistered_pin\":%d,\"leds\":%d,\"pulses\":%d}", path, LED_STRIP_TEST_PIN,
                         LED_STRIP_UNREGISTERED_PIN, LED_STRIP_TEST_LEDS, LED_STRIP_FRAMES * LED_STRIP_TEST_LEDS * LED_STRIP_BITS_PER_LED) < (int)sizeof(args));
    // Creating the RMT channel glitches the pin; measure that overhead instead of assuming it.
    // WS2812 encodes every bit, zero or one, as a single high pulse.
    claw_test_lua_expect_code("local probe = require('pcnt').new({edge_gpio = args.pin})\n"
                              "probe:start()\n"
                              "require('led_strip').new(args.pin, args.leds):close()\n"
                              "local overhead = probe:get_count()\n"
                              "probe:clear()\n"
                              "dofile(args.path)\n"
                              "local pulses = probe:get_count() - overhead\n"
                              "probe:close()\n"
                              "assert(pulses == args.pulses, 'counted ' .. pulses .. ' pulses')\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("led_strip_rainbow example animates a strip", "[led_strip][example]")
{
    char path[LED_STRIP_PATH_BYTES], args[LED_STRIP_ARGS_BYTES + LED_STRIP_PATH_BYTES];
    claw_test_lua_path("led_strip_rainbow.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"path\":\"%s\",\"gpio\":%d,\"led_count\":%d,\"window_ms\":%d}", path, LED_STRIP_TEST_PIN,
                         LED_STRIP_TEST_LEDS, LED_STRIP_IDLE_MS) < (int)sizeof(args));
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
