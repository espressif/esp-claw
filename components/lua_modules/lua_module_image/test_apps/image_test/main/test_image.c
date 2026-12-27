/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "frame_probe.h"
#include "lua_image.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_thread.h"
#include "lua_module_time.h"
#include "sdkconfig.h"
#include "unity.h"

#define IMAGE_PATH_BYTES     256
#define IMAGE_ARGS_BYTES     (2 * IMAGE_PATH_BYTES)
#define IMAGE_RELAY_JPEG     "relay_640x480.jpg"
#define IMAGE_RELAY_SECONDS  2
#if CONFIG_IDF_TARGET_LINUX
#define IMAGE_JPEG_ARGS          "{\"codec\":false}"
#define IMAGE_MEM_EXPORT_ARGS    "{\"codec\":false,\"phase\":\"export\"}"
#define IMAGE_MEM_TRANSFORM_ARGS "{\"codec\":false,\"phase\":\"transform\"}"
#else
#define IMAGE_JPEG_ARGS          "{\"codec\":true}"
#define IMAGE_MEM_EXPORT_ARGS    "{\"codec\":true,\"phase\":\"export\"}"
#define IMAGE_MEM_TRANSFORM_ARGS "{\"codec\":true,\"phase\":\"transform\"}"
#endif

CLAW_TEST_LUA_EMBEDDED(frame_transfer_lua);
CLAW_TEST_LUA_EMBEDDED(frame_transform_lua);
CLAW_TEST_LUA_EMBEDDED(jpeg_codec_lua);
CLAW_TEST_LUA_EMBEDDED(image_png_roundtrip_lua);
CLAW_TEST_LUA_EMBEDDED(image_file_convert_lua);
CLAW_TEST_LUA_EMBEDDED(image_ipc_relay_lua);
CLAW_TEST_LUA_EMBEDDED(frame_finalizer_lua);
CLAW_TEST_LUA_EMBEDDED(image_memory_lua);
CLAW_TEST_LUA_EMBEDDED(image_transform_save_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("frame_transfer.lua", frame_transfer_lua),
    CLAW_TEST_LUA_SCRIPT("frame_transform.lua", frame_transform_lua),
    CLAW_TEST_LUA_SCRIPT("jpeg_codec.lua", jpeg_codec_lua),
    CLAW_TEST_LUA_SCRIPT("image_png_roundtrip.lua", image_png_roundtrip_lua),
    CLAW_TEST_LUA_SCRIPT("image_file_convert.lua", image_file_convert_lua),
    CLAW_TEST_LUA_SCRIPT("image_ipc_relay.lua", image_ipc_relay_lua),
    CLAW_TEST_LUA_SCRIPT("frame_finalizer.lua", frame_finalizer_lua),
    CLAW_TEST_LUA_SCRIPT("image_memory.lua", image_memory_lua),
    CLAW_TEST_LUA_SCRIPT("image_transform_save.lua", image_transform_save_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_image_register(runtime);
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "frame_probe", frame_probe_open, NULL, NULL);
    }
    if (err == ESP_OK) {
        err = lua_module_thread_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_runtime_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_storage_register(runtime, NULL);
    }
    return err == ESP_OK ? lua_module_time_register(runtime, NULL) : err;
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("image frames move between jobs without copying their storage", "[image]")
{
    char path[IMAGE_PATH_BYTES], args[IMAGE_ARGS_BYTES];
    claw_test_lua_path("frame_transfer.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"script\":\"%s\"}", path) < (int)sizeof(args));
    claw_test_lua_expect_file("frame_transfer.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("image crop and rotate match a reference and convert on request", "[image]")
{
    claw_test_lua_expect_file("frame_transform.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("image JPEG round-trips with the codec and fails cleanly without it", "[image][jpeg]")
{
    claw_test_lua_expect_file("jpeg_codec.lua", IMAGE_JPEG_ARGS, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("image calls keep source pixels alive when finalizers release the frame", "[image]")
{
    claw_test_lua_expect_file("frame_finalizer.lua", NULL, CLAW_LUA_JOB_DONE, "\"hits\":");
}

TEST_CASE("image PNG files decode every color type and re-encode losslessly", "[image][png]")
{
    claw_test_lua_expect_file("image_png_roundtrip.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("image pipelines bound peak memory, recover after release and handle OOM cleanly", "[image][memory]")
{
    claw_test_lua_expect_file("image_memory.lua", IMAGE_MEM_EXPORT_ARGS, CLAW_LUA_JOB_DONE, "\"base_free\":");
    claw_test_lua_expect_file("image_memory.lua", IMAGE_MEM_TRANSFORM_ARGS, CLAW_LUA_JOB_DONE, "\"base_free\":");
}

TEST_CASE("image shipped example transforms and saves PNG files", "[image][examples]")
{
    char in_path[IMAGE_PATH_BYTES], out_path[IMAGE_PATH_BYTES];
    char code_args[IMAGE_ARGS_BYTES], ex_args[2 * IMAGE_ARGS_BYTES];
    claw_test_lua_path("example_input.png", in_path, sizeof(in_path));
    claw_test_lua_path("example_output.png", out_path, sizeof(out_path));
    TEST_ASSERT(snprintf(code_args, sizeof(code_args), "{\"input\":\"%s\"}", in_path) < (int)sizeof(code_args));
    claw_test_lua_expect_code("local image, probe = require('image'), require('frame_probe')\n"
                              "local src <close> = probe.pattern(64, 48, 'RGBP')\n"
                              "assert(image.save_file(args.input, src))\n"
                              "return true",
                              code_args, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT(snprintf(ex_args, sizeof(ex_args),
                         "{\"input\":\"%s\",\"output\":\"%s\",\"crop\":{\"x\":8,\"y\":4,\"width\":32,\"height\":24},"
                         "\"rotate\":90,\"width\":48,\"height\":64,\"flip_x\":true,\"filter\":\"bilinear\"}",
                         in_path, out_path) < (int)sizeof(ex_args));
    claw_test_lua_expect_file("image_transform_save.lua", ex_args, CLAW_LUA_JOB_DONE, "\"saved\":");
}

#if !CONFIG_IDF_TARGET_LINUX
TEST_CASE("image JPEG files convert, resize and save through DATA paths", "[image][jpeg]")
{
    claw_test_lua_expect_file("image_file_convert.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("image JPEG frames relay between two VMs without copies", "[image][jpeg]")
{
    char path[IMAGE_PATH_BYTES], args[IMAGE_ARGS_BYTES];
    claw_test_lua_path(IMAGE_RELAY_JPEG, path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"jpeg\":\"%s\"}", path) < (int)sizeof(args));
    claw_test_lua_expect_code("local image, probe = require('image'), require('frame_probe')\n"
                              "local source <close> = probe.pattern(640, 480, 'RGBP')\n"
                              "local jpeg <close> = image.convert(source, image.JPEG)\n"
                              "assert(image.save_file(args.jpeg, jpeg))\n"
                              "return true", args, CLAW_LUA_JOB_DONE, NULL);
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"jpeg\":\"%s\",\"seconds\":%d,\"probe\":true}", path, IMAGE_RELAY_SECONDS) <
                (int)sizeof(args));
    claw_test_lua_expect_file("image_ipc_relay.lua", args, CLAW_LUA_JOB_DONE, "\"address_checks\":");
}
#endif
