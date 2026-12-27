/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_ir.h"
#include "lua_module_time.h"
#include "unity.h"

// lua_module_ir reads the bundled protocols from this path under CLAW_PATH_SYSTEM.
#define IR_BUNDLE_DIR    "ir"
#define IR_BUNDLE_FILE   "protocols.jsonl"
#define IR_PATH_BYTES    256
#define IR_DIR_MODE      0775

CLAW_TEST_LUA_EMBEDDED(ir_capture_vectors_lua);
CLAW_TEST_LUA_EMBEDDED(ir_codec_lua);
CLAW_TEST_LUA_EMBEDDED(ir_json_protocols_lua);
CLAW_TEST_LUA_EMBEDDED(ir_protocol_register_lua);
CLAW_TEST_LUA_EMBEDDED(ir_remote_lib_lua);
CLAW_TEST_LUA_EMBEDDED(ir_remote_lua);
CLAW_TEST_LUA_EMBEDDED(protocols_jsonl);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("ir_capture_vectors.lua", ir_capture_vectors_lua),
    CLAW_TEST_LUA_SCRIPT("ir_codec.lua", ir_codec_lua),
    CLAW_TEST_LUA_SCRIPT("ir_json_protocols.lua", ir_json_protocols_lua),
    CLAW_TEST_LUA_SCRIPT("ir_protocol_register.lua", ir_protocol_register_lua),
    CLAW_TEST_LUA_SCRIPT("ir_remote_lib.lua", ir_remote_lib_lua),
    // Shipped library, staged next to the scripts so require("ir_remote") finds it.
    CLAW_TEST_LUA_SCRIPT("ir_remote.lua", ir_remote_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_ir_register(runtime);
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

static void stage_bundle(void)
{
    char path[IR_PATH_BYTES];
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/" IR_BUNDLE_DIR, claw_test_runner_root()) < (int)sizeof(path));
    TEST_ASSERT(mkdir(path, IR_DIR_MODE) == 0 || errno == EEXIST);
    TEST_ASSERT(snprintf(path, sizeof(path), "%s/" IR_BUNDLE_DIR "/" IR_BUNDLE_FILE, claw_test_runner_root()) < (int)sizeof(path));
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    // EMBED_TXTFILES appends a NUL that is not part of the file.
    const size_t size = (size_t)(protocols_jsonl_end - protocols_jsonl_start) - 1;
    const size_t written = fwrite(protocols_jsonl_start, 1, size, file);
    TEST_ASSERT_EQUAL(0, fclose(file));
    TEST_ASSERT_EQUAL(size, written);
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    stage_bundle();
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("ir builtin tables decode real remote captures", "[ir]")
{
    claw_test_lua_expect_file("ir_capture_vectors.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("ir builtin protocols encode and decode round trip", "[ir]")
{
    claw_test_lua_expect_file("ir_codec.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("ir air conditioner protocols honor their capabilities", "[ir]")
{
    claw_test_lua_expect_file("ir_json_protocols.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("ir protocol.register adds encode-only Lua protocols", "[ir]")
{
    claw_test_lua_expect_file("ir_protocol_register.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("ir_remote library handles keys, learning and AC state", "[ir]")
{
    claw_test_lua_expect_file("ir_remote_lib.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}
