/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_driver_adc.h"
#include "lua_module_time.h"
#include "sdkconfig.h"
#include "soc/adc_channel.h"
#include "unity.h"

#if CONFIG_IDF_TARGET_ESP32P4
// GPIO 19 is ADC1 channel 3 and GPIO 20 is ADC1 channel 4 on ESP32-P4.
#define ADC_TEST_GPIO            ADC1_CHANNEL_3_GPIO_NUM
#define ADC_UNREGISTERED_GPIO    ADC1_CHANNEL_4_GPIO_NUM
#define ADC_TEST_GPIO_RESOURCE   "gpio:19"
#define ADC_TEST_CHAN_RESOURCE   "adc_channel:0:3"
#elif CONFIG_IDF_TARGET_ESP32S31
// GPIO 46 is ADC1 channel 4 and GPIO 47 is ADC1 channel 5 on ESP32-S31 (free on ESP-Mosaico).
#define ADC_TEST_GPIO            ADC1_CHANNEL_4_GPIO_NUM
#define ADC_UNREGISTERED_GPIO    ADC1_CHANNEL_5_GPIO_NUM
#define ADC_TEST_GPIO_RESOURCE   "gpio:46"
#define ADC_TEST_CHAN_RESOURCE   "adc_channel:0:4"
#elif CONFIG_IDF_TARGET_ESP32C3
// GPIO 3 is ADC1 channel 3 and GPIO 4 is ADC1 channel 4 on ESP32-C3.
#define ADC_TEST_GPIO            ADC1_CHANNEL_3_GPIO_NUM
#define ADC_UNREGISTERED_GPIO    ADC1_CHANNEL_4_GPIO_NUM
#define ADC_TEST_GPIO_RESOURCE   "gpio:3"
#define ADC_TEST_CHAN_RESOURCE   "adc_channel:0:3"
#else
// GPIO 4 is ADC1 channel 3 on ESP32-S3 and free on DevKitC; GPIO 5 (ADC1 channel 4) stays unregistered.
#define ADC_TEST_GPIO            4
#define ADC_UNREGISTERED_GPIO    5
#define ADC_TEST_GPIO_RESOURCE   "gpio:4"
#define ADC_TEST_CHAN_RESOURCE   "adc_channel:0:3"
#endif
#define ADC_SAMPLES              5
#define ADC_ARGS_BYTES           96

CLAW_TEST_LUA_EMBEDDED(adc_read_lua);
CLAW_TEST_LUA_EMBEDDED(adc_voltage_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("adc_read.lua", adc_read_lua),
    CLAW_TEST_LUA_SCRIPT("adc_voltage.lua", adc_voltage_lua),
};

static const claw_hw_resource_config_t s_resources[] = {
    {.resource = ADC_TEST_GPIO_RESOURCE},
    {.resource = "adc_unit:0"},
    {.resource = ADC_TEST_CHAN_RESOURCE},
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_adc_register(runtime);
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

TEST_CASE("adc channels validate config, sample in range and release on close", "[adc]")
{
    char args[ADC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio\":%d,\"unregistered_gpio\":%d,\"samples\":%d}", ADC_TEST_GPIO, ADC_UNREGISTERED_GPIO,
                         ADC_SAMPLES) < (int)sizeof(args));
    claw_test_lua_expect_file("adc_read.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("adc_voltage example averages samples on a registered pin", "[adc][example]")
{
    char args[ADC_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpio\":%d,\"samples\":%d,\"interval_ms\":1}", ADC_TEST_GPIO, ADC_SAMPLES) < (int)sizeof(args));
    claw_test_lua_expect_file("adc_voltage.lua", args, CLAW_LUA_JOB_DONE, "\"samples\":5");
}
