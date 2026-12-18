/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_driver_uart.h"
#include "lua_module_time.h"
#include "unity.h"

// Port 0 carries the console; GPIO 4 is free on ESP32-S3 DevKitC and loops back through the GPIO matrix.
#define UART_TEST_PORT        1
#define UART_TEST_PIN         4
#define UART_UNREGISTERED_PIN 5
#define UART_INVALID_PORT     99
#define UART_TEST_BAUD        115200
#define UART_SLOW_BAUD        9600
#define UART_TIMEOUT_MS       200
#define UART_ARGS_BYTES       160

CLAW_TEST_LUA_EMBEDDED(uart_loopback_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("uart_loopback.lua", uart_loopback_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "uart_bus:1"}, {.resource = "gpio:4"}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_uart_register(runtime);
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

TEST_CASE("uart single-wire loopback echoes text, bytes and frame formats", "[uart]")
{
    char args[UART_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"port\":%d,\"pin\":%d,\"unregistered_pin\":%d,\"invalid_port\":%d,\"baud\":%d,\"slow_baud\":%d,\"timeout_ms\":%d}",
                         UART_TEST_PORT, UART_TEST_PIN, UART_UNREGISTERED_PIN, UART_INVALID_PORT, UART_TEST_BAUD, UART_SLOW_BAUD, UART_TIMEOUT_MS) < (int)sizeof(args));
    claw_test_lua_expect_file("uart_loopback.lua", args, CLAW_LUA_JOB_DONE, NULL);
}
