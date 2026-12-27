/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>

#include "claw_hw_registry.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_image.h"
#include "lua_module_camera.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_thread.h"
#include "lua_module_time.h"
#include "mock_v4l2_camera.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(camera_probe_and_errors_lua);
CLAW_TEST_LUA_EMBEDDED(camera_policy_and_wait_lua);
CLAW_TEST_LUA_EMBEDDED(camera_ipc_and_drain_lua);
CLAW_TEST_LUA_EMBEDDED(camera_stability_and_faults_lua);
CLAW_TEST_LUA_EMBEDDED(camera_perf_lua);
CLAW_TEST_LUA_EMBEDDED(camera_capture_lua);
CLAW_TEST_LUA_EMBEDDED(camera_stream_ipc_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("camera_probe_and_errors.lua", camera_probe_and_errors_lua),
    CLAW_TEST_LUA_SCRIPT("camera_policy_and_wait.lua", camera_policy_and_wait_lua),
    CLAW_TEST_LUA_SCRIPT("camera_ipc_and_drain.lua", camera_ipc_and_drain_lua),
    CLAW_TEST_LUA_SCRIPT("camera_stability_and_faults.lua", camera_stability_and_faults_lua),
    CLAW_TEST_LUA_SCRIPT("camera_perf.lua", camera_perf_lua),
    CLAW_TEST_LUA_SCRIPT("camera_capture.lua", camera_capture_lua),
    CLAW_TEST_LUA_SCRIPT("camera_stream_ipc.lua", camera_stream_ipc_lua),
};

static const claw_hw_resource_config_t s_hw_resources[] = {
    {.resource = "device:camera", .policy = CLAW_HW_EXCLUSIVE},
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_camera_register(runtime);
    if (err == ESP_OK) {
        err = lua_module_image_register(runtime);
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
    if (err == ESP_OK) {
        err = lua_module_time_register(runtime, NULL);
    }
    if (err == ESP_OK) {
        err = claw_lua_runtime_register_module(runtime, "cam_mock", luaopen_cam_mock, NULL, NULL);
    }
    return err;
}

void claw_test_case_setup(void)
{
    mock_v4l2_reset();
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install,
        .hw_resources = s_hw_resources,
        .hw_resource_count = sizeof(s_hw_resources) / sizeof(s_hw_resources[0]),
        .job_timeout_ms = 30000,
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
    TEST_ASSERT_EQUAL_UINT32(0, mock_v4l2_active_fds());
    TEST_ASSERT_EQUAL_UINT32(0, mock_v4l2_mapped_buffers());
}

TEST_CASE("camera probes capabilities and enforces argument and lease contracts", "[camera]")
{
    claw_test_lua_expect_file("camera_probe_and_errors.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("camera supports dual streams, latest/fifo policy, settle, wait.any and controls", "[camera]")
{
    claw_test_lua_expect_file("camera_policy_and_wait.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("camera transfers borrowed buffers over IPC without deadlock and drains cleanly", "[camera][ipc]")
{
    char path[256], args[320];
    claw_test_lua_path("camera_ipc_and_drain.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"script\":\"%s\"}", path) < (int)sizeof(args));
    claw_test_lua_expect_file("camera_ipc_and_drain.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("camera stays leak-free across repeated reconfigure cycles and fault injections", "[camera][stability]")
{
    claw_test_lua_expect_file("camera_stability_and_faults.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("camera sustains streaming throughput and cross-VM IPC rate without errors", "[camera][perf]")
{
    char path[256], args[320];
    claw_test_lua_path("camera_perf.lua", path, sizeof(path));
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"script\":\"%s\"}", path) < (int)sizeof(args));
    claw_test_lua_expect_file("camera_perf.lua", args, CLAW_LUA_JOB_DONE, "\"fifo_fps\":");
}

TEST_CASE("camera shipped examples run cleanly end to end", "[camera][examples]")
{
    claw_test_lua_expect_file("camera_capture.lua", "{\"hmirror\":true,\"settle\":0}", CLAW_LUA_JOB_DONE, "\"bytes\":");
    claw_test_lua_expect_file("camera_stream_ipc.lua", "{\"frames\":6,\"policy\":\"fifo\",\"timeout_ms\":3000}",
                              CLAW_LUA_JOB_DONE, "\"processed\":6");
}
