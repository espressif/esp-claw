/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <stdio.h>

#include "claw_lua_module.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lauxlib.h"
#include "lua_driver_touch.h"
#include "lua_module_time.h"
#include "touch_sensor_lowlevel.h"
#include "unity.h"

// The linux simulator maps touch channel N to GPIO N, so the cases use the two names interchangeably.
#define TOUCH_TEST_GPIO_A            4
#define TOUCH_TEST_GPIO_B            5
#define TOUCH_TEST_GPIO_NON_TOUCH    21
#define TOUCH_TEST_GPIO_UNREGISTERED 6
// touch_sensor_lowlevel aligns hardware readings to this count at start and the driver scales thresholds from it;
// the simulator replays readings as given, so the idle reading starts there too.
#define TOUCH_TEST_REFERENCE_COUNT   5000
#define TOUCH_TEST_IDLE_RAW          TOUCH_TEST_REFERENCE_COUNT
#define TOUCH_TEST_PRESS_RAW         5500
#define TOUCH_TEST_THRESHOLD_MILLI   20
#define TOUCH_TEST_THRESHOLD         (TOUCH_TEST_REFERENCE_COUNT * TOUCH_TEST_THRESHOLD_MILLI / 1000)
// The FSM takes its baseline from roughly the first half second; a press inside that window becomes the baseline.
#define TOUCH_TEST_SETTLE_MS         1000
#define TOUCH_TEST_WAIT_MS           1000
#define TOUCH_TEST_POLL_MS           10
#define TOUCH_TEST_ARGS_BYTES        320

CLAW_TEST_LUA_EMBEDDED(touch_cases_lua);
CLAW_TEST_LUA_EMBEDDED(touch_read_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("touch_cases.lua", touch_cases_lua),
    CLAW_TEST_LUA_SCRIPT("touch_read.lua", touch_read_lua),
};

static const claw_hw_resource_config_t s_resources[] = {
    {.resource = "touch_ctrl"},
    {.resource = "gpio:4"},
    {.resource = "gpio:5"},
    {.resource = "gpio:21"},
};

// touch_sensor_lowlevel 1.0.2's simulator never frees the channel list that create() copies; the chip build does.
const char *__lsan_default_suppressions(void)
{
    return "leak:touch_sensor_lowlevel_create\n";
}

// One replay row per channel: {timestamp, raw}. The simulator rereads the row every sample period.
typedef uint32_t touch_test_row_t[2];

static touch_test_row_t s_sim_rows[SOC_TOUCH_MAX_CHAN_ID + 1];

const touch_test_row_t *weak_get_data_buffer(uint32_t channel)
{
    return channel <= SOC_TOUCH_MAX_CHAN_ID ? (const touch_test_row_t *)&s_sim_rows[channel] : NULL;
}

uint32_t weak_get_data_buffer_size(uint32_t channel)
{
    return channel <= SOC_TOUCH_MAX_CHAN_ID ? 1 : 0;
}

static int lua_touch_test_set_raw(lua_State *L)
{
    lua_Integer channel = luaL_checkinteger(L, 1);
    lua_Integer raw = luaL_checkinteger(L, 2);
    luaL_argcheck(L, channel >= SOC_TOUCH_MIN_CHAN_ID && channel <= SOC_TOUCH_MAX_CHAN_ID, 1, "touch channel out of range");
    luaL_argcheck(L, raw >= 0 && raw <= UINT32_MAX, 2, "raw out of range");
    s_sim_rows[channel][1] = (uint32_t)raw;
    return 0;
}

static int luaopen_touch_test(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"set_raw", lua_touch_test_set_raw},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_driver_touch_register(runtime);
    if (err == ESP_OK) {
        err = lua_module_time_register(runtime, NULL);
    }
    return err == ESP_OK ? claw_lua_runtime_register_module(runtime, "touch_test", luaopen_touch_test, NULL, NULL) : err;
}

void claw_test_case_setup(void)
{
    for (size_t i = 0; i < sizeof(s_sim_rows) / sizeof(s_sim_rows[0]); i++) {
        s_sim_rows[i][1] = TOUCH_TEST_IDLE_RAW;
    }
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

static void expect_case(const char *name)
{
    char args[TOUCH_TEST_ARGS_BYTES];
    int len = snprintf(args, sizeof(args),
                       "{\"case\":\"%s\",\"gpio_a\":%d,\"gpio_b\":%d,\"non_touch\":%d,\"unregistered\":%d,\"idle_raw\":%d,"
                       "\"press_raw\":%d,\"threshold_milli\":%d,\"threshold\":%d,\"settle_ms\":%d,\"wait_ms\":%d,\"poll_ms\":%d}",
                       name, TOUCH_TEST_GPIO_A, TOUCH_TEST_GPIO_B, TOUCH_TEST_GPIO_NON_TOUCH, TOUCH_TEST_GPIO_UNREGISTERED,
                       TOUCH_TEST_IDLE_RAW, TOUCH_TEST_PRESS_RAW, TOUCH_TEST_THRESHOLD_MILLI, TOUCH_TEST_THRESHOLD,
                       TOUCH_TEST_SETTLE_MS, TOUCH_TEST_WAIT_MS, TOUCH_TEST_POLL_MS);
    TEST_ASSERT(len > 0 && len < (int)sizeof(args));
    claw_test_lua_expect_file("touch_cases.lua", args, CLAW_LUA_JOB_DONE, " ok");
}

TEST_CASE("touch rejects invalid options and pins", "[touch]")
{
    expect_case("invalid_args");
}

TEST_CASE("touch reports a press and release on one key only", "[touch]")
{
    expect_case("press_release");
}

TEST_CASE("touch emits state change events via wait_event and wait.any", "[touch]")
{
    expect_case("events");
}

TEST_CASE("touch keeps its pins and the controller busy until closed", "[touch]")
{
    expect_case("busy");
}

TEST_CASE("touch_read example samples two keys", "[touch][example]")
{
    char args[TOUCH_TEST_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"gpios\":[%d,%d],\"samples\":2,\"interval_ms\":%d}", TOUCH_TEST_GPIO_A,
                         TOUCH_TEST_GPIO_B, TOUCH_TEST_POLL_MS) < (int)sizeof(args));
    claw_test_lua_expect_file("touch_read.lua", args, CLAW_LUA_JOB_DONE, NULL);
}
