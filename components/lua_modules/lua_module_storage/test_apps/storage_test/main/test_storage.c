/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_paths.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_storage.h"
#include "unity.h"

// Exceeds 32-bit Lua integers to cover the decimal-string fallback; storage_api.lua checks the same values.
#define STORAGE_TOTAL_BYTES 0x200000000ULL
#define STORAGE_FREE_BYTES  0x80000000ULL

CLAW_TEST_LUA_EMBEDDED(storage_api_lua);
CLAW_TEST_LUA_EMBEDDED(storage_remove_tree_lua);
CLAW_TEST_LUA_EMBEDDED(storage_save_file_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("storage_api.lua", storage_api_lua),
    CLAW_TEST_LUA_SCRIPT("storage_remove_tree.lua", storage_remove_tree_lua),
    CLAW_TEST_LUA_SCRIPT("storage_save_file.lua", storage_save_file_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_storage_register(runtime, NULL);
}

static esp_err_t fixed_space(void *ctx, uint64_t *total_bytes, uint64_t *free_bytes)
{
    (void)ctx;
    *total_bytes = STORAGE_TOTAL_BYTES;
    *free_bytes = STORAGE_FREE_BYTES;
    return ESP_OK;
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
    };
    claw_test_lua_begin(&config);
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set_space_provider(CLAW_PATH_DATA, fixed_space, NULL));
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("storage creates, inspects, lists and removes DATA paths", "[storage]")
{
    claw_test_lua_expect_file("storage_api.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("storage remove_tree guards the root, reports errors and limits depth", "[storage]")
{
    claw_test_lua_expect_file("storage_remove_tree.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("storage_save_file example creates and then replaces a file", "[storage][example]")
{
    claw_test_lua_expect_file("storage_save_file.lua", "{\"text\":\"first\"}", CLAW_LUA_JOB_DONE, "\"size\":5");
    // The second run takes the replace path; only the final file remains, without the temporary copy.
    claw_test_lua_expect_file("storage_save_file.lua", "{\"text\":\"second!\"}", CLAW_LUA_JOB_DONE, "\"entries\":[\"note.txt\"]");
    claw_test_lua_expect_code("local storage = require('storage')\n"
                              "local file <close> = assert(io.open(storage.join_path(storage.get_root_dir(), 'notes', 'note.txt'), 'rb'))\n"
                              "assert(file:read('a') == 'second!')\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
}
