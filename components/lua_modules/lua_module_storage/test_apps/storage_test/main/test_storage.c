/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "claw_paths.h"
#include "claw_restart.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_storage.h"
#include "lua_module_system.h"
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

static struct {
    bool pending;
    bool pinned;
    uint32_t delay_ms;
    char reason[32];
} s_restart_state;
#define HOST_RESTART ((claw_restart_handle_t)&s_restart_state)

static esp_err_t s_format_result = ESP_OK;
static unsigned s_format_requests;

esp_err_t __real_claw_restart_request(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason);
esp_err_t __real_claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                                claw_restart_commit_fn_t commit, void *ctx);
esp_err_t __real_claw_restart_cancel(claw_restart_handle_t handle);

esp_err_t __wrap_claw_restart_request(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason)
{
    if (handle != HOST_RESTART) {
        return __real_claw_restart_request(handle, delay_ms, reason);
    }
    if (s_restart_state.pending) {
        return ESP_ERR_INVALID_STATE;
    }
    s_restart_state.pending = true;
    s_restart_state.pinned = false;
    s_restart_state.delay_ms = delay_ms;
    snprintf(s_restart_state.reason, sizeof(s_restart_state.reason), "%s", reason ? reason : "");
    return ESP_OK;
}

esp_err_t __wrap_claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                                claw_restart_commit_fn_t commit, void *ctx)
{
    if (handle != HOST_RESTART) {
        return __real_claw_restart_request_committed(handle, delay_ms, reason, commit, ctx);
    }
    esp_err_t err = __wrap_claw_restart_request(handle, delay_ms, reason);
    if (err == ESP_OK) {
        err = commit(ctx);
        s_restart_state.pending = s_restart_state.pinned = (err == ESP_OK);
    }
    return err;
}

esp_err_t __wrap_claw_restart_cancel(claw_restart_handle_t handle)
{
    if (handle != HOST_RESTART) {
        return __real_claw_restart_cancel(handle);
    }
    if (!s_restart_state.pending) {
        return ESP_ERR_NOT_FOUND;
    }
    if (s_restart_state.pinned) {
        return ESP_ERR_INVALID_STATE;
    }
    s_restart_state.pending = false;
    return ESP_OK;
}

static esp_err_t commit_storage_format(void *ctx)
{
    TEST_ASSERT_EQUAL_PTR(&s_format_requests, ctx);
    if (s_format_result == ESP_OK) {
        s_format_requests++;
    }
    return s_format_result;
}

static esp_err_t install_plain(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_storage_register(runtime, NULL);
}

static esp_err_t install_with_restart(claw_lua_runtime_handle_t runtime, void *ctx)
{
    claw_restart_handle_t restart = ctx;
    const lua_module_system_config_t system_config = {.restart = restart};
    esp_err_t err = lua_module_system_register(runtime, &system_config);
    if (err == ESP_OK) {
        const lua_module_storage_config_t storage_config = {
            .restart = restart,
            .commit_format = commit_storage_format,
            .format_ctx = &s_format_requests,
        };
        err = lua_module_storage_register(runtime, &storage_config);
    }
    return err;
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
    memset(&s_restart_state, 0, sizeof(s_restart_state));
    s_format_result = ESP_OK;
    s_format_requests = 0;
}

void claw_test_case_teardown(void)
{
    memset(&s_restart_state, 0, sizeof(s_restart_state));
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

static void begin_plain_storage(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install_plain,
    };
    claw_test_lua_begin(&config);
    TEST_ASSERT_EQUAL(ESP_OK, claw_paths_set_space_provider(CLAW_PATH_DATA, fixed_space, NULL));
}

TEST_CASE("storage creates, inspects, lists and removes DATA paths", "[storage]")
{
    begin_plain_storage();
    claw_test_lua_expect_file("storage_api.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("storage remove_tree guards the root, reports errors and limits depth", "[storage]")
{
    begin_plain_storage();
    claw_test_lua_expect_file("storage_remove_tree.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("storage_save_file example creates and then replaces a file", "[storage][example]")
{
    begin_plain_storage();
    claw_test_lua_expect_file("storage_save_file.lua", "{\"text\":\"first\"}", CLAW_LUA_JOB_DONE, "\"size\":5");
    // The second run takes the replace path; only the final file remains, without the temporary copy.
    claw_test_lua_expect_file("storage_save_file.lua", "{\"text\":\"second!\"}", CLAW_LUA_JOB_DONE, "\"entries\":[\"note.txt\"]");
    claw_test_lua_expect_code("local storage = require('storage')\n"
                              "local file <close> = assert(io.open(storage.join_path(storage.get_root_dir(), 'notes', 'note.txt'), 'rb'))\n"
                              "assert(file:read('a') == 'second!')\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
}

static esp_err_t approve_operation(const char *api, const char *args, void *ctx)
{
    if (api && args && !strcmp(api, "system.restart") && strstr(args, "delay_ms") && strstr(args, "reason")) {
        return ESP_OK;
    }
    if (api && args && !strcmp(api, "storage.format_data") && strstr(args, claw_paths_get(CLAW_PATH_DATA))) {
        return ESP_OK;
    }
    return ESP_FAIL;
}

TEST_CASE("storage format_data coordinates committed restart and failure rollback", "[storage]")
{
    const claw_test_lua_config_t config = {
        .install = install_with_restart,
        .install_ctx = HOST_RESTART,
    };
    claw_test_lua_begin(&config);

    claw_test_lua_expect_operation("assert(require('system').restart()); return true", approve_operation);
    TEST_ASSERT_TRUE(s_restart_state.pending && s_restart_state.delay_ms == 500 && strcmp(s_restart_state.reason, "lua") == 0);

    claw_test_lua_expect_operation("local r,e=require('storage').format_data(); assert(r==nil and e.code=='busy'); return true",
                                   approve_operation);
    TEST_ASSERT_EQUAL_UINT(0, s_format_requests);

    s_restart_state.pending = false;
    claw_test_lua_expect_operation("assert(require('storage').format_data()); return true", approve_operation);
    TEST_ASSERT_EQUAL_UINT(1, s_format_requests);
    TEST_ASSERT_TRUE(s_restart_state.pending && s_restart_state.pinned && s_restart_state.delay_ms == 500);
    claw_test_lua_expect_operation("local r,e=require('system').cancel_restart(); assert(r==nil and e.code=='busy'); return true",
                                   approve_operation);

    s_restart_state.pending = s_restart_state.pinned = false;
    s_format_result = ESP_FAIL;
    claw_test_lua_expect_operation("local r,e=require('storage').format_data(); assert(r==nil and e.code=='format_failed'); return true",
                                   approve_operation);
    TEST_ASSERT_EQUAL_UINT(1, s_format_requests);
    TEST_ASSERT_FALSE(s_restart_state.pending);
}
