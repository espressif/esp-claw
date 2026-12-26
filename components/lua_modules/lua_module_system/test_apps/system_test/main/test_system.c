/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "claw_restart.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_system.h"
#include "sdkconfig.h"
#include "unity.h"

#if CONFIG_FREERTOS_USE_TRACE_FACILITY && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#define SYSTEM_STATS_FRAGMENT "\"cpu\":true"
#else
#define SYSTEM_STATS_FRAGMENT NULL
#endif

CLAW_TEST_LUA_EMBEDDED(system_contract_lua);
CLAW_TEST_LUA_EMBEDDED(system_info_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("system_contract.lua", system_contract_lua),
    CLAW_TEST_LUA_SCRIPT("system_info.lua", system_info_lua),
};

static claw_restart_handle_t s_restart;
static uint8_t s_bl_brightness = 80;
static int s_haptic_calls;

static esp_err_t fake_bl_info(lua_system_backlight_info_t *out)
{
    *out = (lua_system_backlight_info_t) {
        .supported = true, .dimmable = true, .brightness = s_bl_brightness
    };
    return ESP_OK;
}

static esp_err_t fake_bl_set_live(uint8_t percent)
{
    s_bl_brightness = percent;
    return ESP_OK;
}

static bool fake_haptic_click(void)
{
    s_haptic_calls++;
    return true;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    const lua_module_system_config_t config = {
        .restart = ctx,
        .backlight = {
            .get_info = fake_bl_info,
            .set_live = fake_bl_set_live,
        },
        .haptic_click = fake_haptic_click,
    };
    return lua_module_system_register(runtime, &config);
}

void claw_test_case_setup(void)
{
    s_bl_brightness = 80;
    s_haptic_calls = 0;
    const claw_restart_config_t restart_config = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_restart_create(&restart_config, &s_restart));
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install, .install_ctx = s_restart,
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    claw_restart_handle_t restart = s_restart;
    s_restart = NULL;
    esp_err_t restart_err = ESP_OK;
    if (restart) {
        // A failed case may leave its restart pending; never let it fire.
        claw_restart_cancel(restart);
        restart_err = claw_restart_delete(restart);
    }
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(ESP_OK, restart_err);
}

TEST_CASE("system reports chip, firmware, memory pools and task statistics", "[system]")
{
    claw_test_lua_expect_file("system_contract.lua", NULL, CLAW_LUA_JOB_DONE, SYSTEM_STATS_FRAGMENT);
}

TEST_CASE("system_info example returns a health summary", "[system][example]")
{
    claw_test_lua_expect_file("system_info.lua", NULL, CLAW_LUA_JOB_DONE, "\"memory\":");
}

static esp_err_t approve_operation(const char *api, const char *args, void *ctx)
{
    if (api && args && !strcmp(api, "system.restart") && strstr(args, "delay_ms") && strstr(args, "reason")) {
        return ESP_OK;
    }
    return ESP_FAIL;
}

TEST_CASE("system schedules, rejects a second and cancels a restart", "[system]")
{
    claw_test_lua_expect_operation("local system = require('system')\n"
                                   "assert(not pcall(system.restart, {delay_ms = -1}))\n"
                                   "assert(not pcall(system.restart, {reason = string.rep('x', 32)}))\n"
                                   "assert(system.restart({delay_ms = 86400000, reason = 'test'}))\n"
                                   "local ok, err = system.restart({delay_ms = 86400000})\n"
                                   "assert(ok == nil and err.code == 'busy', err and err.code)\n"
                                   "assert(system.cancel_restart())\n"
                                   "ok, err = system.cancel_restart()\n"
                                   "assert(ok == nil and err.code == 'not_pending', err and err.code)\n"
                                   "return true", approve_operation);
}

TEST_CASE("system controls backlight and haptic click", "[system]")
{
    claw_test_lua_expect_code("local system = require('system')\n"
                              "local info = assert(system.backlight.info())\n"
                              "assert(info.supported and info.dimmable and info.brightness == 80)\n"
                              "assert(system.backlight.set(55))\n"
                              "assert(system.backlight.get() == 55)\n"
                              "assert(not pcall(system.backlight.set, 0))\n"
                              "assert(not pcall(system.backlight.set, 101))\n"
                              "assert(system.language == nil)\n"
                              "assert(system.haptic_click() == true)\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT_EQUAL_UINT8(55, s_bl_brightness);
    TEST_ASSERT_EQUAL_INT(1, s_haptic_calls);
}
