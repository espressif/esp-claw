/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "driver/ledc.h"
#include "lua_driver_pcnt.h"
#include "lua_module_time.h"
#include "sdkconfig.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; PCNT samples the source pin through the GPIO matrix, so no jumper is needed.
#define PCNT_TEST_PIN          4
#define PCNT_UNREGISTERED_PIN  5
#define PCNT_SOURCE_HZ         1000
#define PCNT_SOURCE_TIMER      LEDC_TIMER_0
#define PCNT_SOURCE_CHANNEL    LEDC_CHANNEL_0
#define PCNT_SOURCE_RESOLUTION LEDC_TIMER_10_BIT
#define PCNT_WINDOW_MS         200
#define PCNT_TOLERANCE_PERCENT 10
#define PCNT_GLITCH_NS         1000
#define PCNT_ARGS_BYTES        160

CLAW_TEST_LUA_EMBEDDED(pcnt_counts_lua);
CLAW_TEST_LUA_EMBEDDED(pcnt_count_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("pcnt_counts.lua", pcnt_counts_lua),
    CLAW_TEST_LUA_SCRIPT("pcnt_count.lua", pcnt_count_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "gpio:4"}};

static bool s_source_running;

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_pcnt_register(runtime);
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

static void source_start(int pin)
{
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = PCNT_SOURCE_RESOLUTION, .timer_num = PCNT_SOURCE_TIMER,
        .freq_hz = PCNT_SOURCE_HZ,
#if CONFIG_IDF_TARGET_ESP32P4
        /* Work around P4 LEDC_GAMMA_RAM store access fault when LEDC_AUTO_CLK picks XTAL. */
        .clk_cfg = LEDC_USE_PLL_DIV_CLK,
#else
        .clk_cfg = LEDC_AUTO_CLK,
#endif
    };
    TEST_ASSERT_EQUAL(ESP_OK, ledc_timer_config(&timer));
    const ledc_channel_config_t channel = {
        .gpio_num = pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = PCNT_SOURCE_CHANNEL, .timer_sel = PCNT_SOURCE_TIMER,
        .duty = (1U << PCNT_SOURCE_RESOLUTION) / 2,
    };
    TEST_ASSERT_EQUAL(ESP_OK, ledc_channel_config(&channel));
    s_source_running = true;
}

static void source_stop(void)
{
    if (!s_source_running) {
        return;
    }
    ledc_stop(LEDC_LOW_SPEED_MODE, PCNT_SOURCE_CHANNEL, 0);
    const ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = PCNT_SOURCE_TIMER, .deconfigure = true};
    ledc_timer_pause(LEDC_LOW_SPEED_MODE, PCNT_SOURCE_TIMER);
    ledc_timer_config(&timer);
    s_source_running = false;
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
    source_stop();
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

TEST_CASE("pcnt counts a PWM source with the configured edge actions", "[pcnt]")
{
    source_start(PCNT_TEST_PIN);
    char args[PCNT_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"unregistered_pin\":%d,\"hz\":%d,\"window_ms\":%d,\"tolerance_percent\":%d,\"glitch_ns\":%d}",
                         PCNT_TEST_PIN, PCNT_UNREGISTERED_PIN, PCNT_SOURCE_HZ, PCNT_WINDOW_MS, PCNT_TOLERANCE_PERCENT, PCNT_GLITCH_NS) < (int)sizeof(args));
    claw_test_lua_expect_file("pcnt_counts.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("pcnt_count example measures the PWM source frequency", "[pcnt][example]")
{
    source_start(PCNT_TEST_PIN);
    char path[PCNT_ARGS_BYTES * 2], args[PCNT_ARGS_BYTES * 3];
    claw_test_lua_path("pcnt_count.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"path\":\"%s\",\"edge_gpio\":%d,\"window_ms\":%d,\"hz\":%d,\"tolerance_percent\":%d}", path,
                         PCNT_TEST_PIN, PCNT_WINDOW_MS, PCNT_SOURCE_HZ, PCNT_TOLERANCE_PERCENT) < (int)sizeof(args));
    // Run the example unchanged and check the frequency it reports.
    claw_test_lua_expect_code("local r = dofile(args.path)\n"
                              "assert(math.abs(r.hz - args.hz) <= args.hz * args.tolerance_percent // 100, 'measured ' .. r.hz .. ' Hz')\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
}
