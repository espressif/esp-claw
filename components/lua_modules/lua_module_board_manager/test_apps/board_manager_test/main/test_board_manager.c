/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_board_manager.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(display_shape_geometry_lua);
CLAW_TEST_LUA_EMBEDDED(display_shape_lua);
CLAW_TEST_LUA_EMBEDDED(board_layout_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("display_shape_geometry.lua", display_shape_geometry_lua),
    CLAW_TEST_LUA_SCRIPT("display_shape.lua", display_shape_lua),
    CLAW_TEST_LUA_SCRIPT("board_layout.lua", board_layout_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_board_manager_register(runtime);
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install,
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("board_manager reports display shape and calibrated orientation", "[board_manager]")
{
    claw_test_lua_expect_code(
        "local bm = require('board_manager')\n"
        "local shape = bm.get_display_shape()\n"
        "assert(shape.shape == 'rounded_rect' and shape.corner_radius == 60)\n"
        "local orient = assert(bm.get_orientation())\n"
        "assert(orient.imu.frame == 'display_rhs')\n"
        "assert(orient.imu.x == '+y' and orient.imu.y == '-x' and orient.imu.z == '+z')\n"
        "assert(orient.camera.rotation == 90 and orient.camera.mirror_x == true and orient.camera.facing == 'front')\n"
        "local info, err = bm.get_board_info()\n"
        "assert(info == nil and type(err) == 'string')\n"
        "return true",
        NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("board_manager display_shape geometry and board_layout example run cleanly", "[board_manager][examples]")
{
    claw_test_lua_expect_file("display_shape_geometry.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
    claw_test_lua_expect_file("board_layout.lua", "{\"width\":240,\"height\":240}", CLAW_LUA_JOB_DONE,
                              "\"shape\":\"rounded_rect\"");
}
