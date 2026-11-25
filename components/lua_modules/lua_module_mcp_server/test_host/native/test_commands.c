/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_app_service.h"

static void install_fixture(claw_app_service_handle_t apps, const char *root, const char *dir, const char *id)
{
    char *stage = NULL;
    assert(asprintf(&stage, "%s/ipc-apps/%s", root, dir) > 0);
    app_registry_install_result_t result;
    assert(claw_app_service_install(apps, &(app_registry_install_config_t) {
        .app_id = id, .source_directory = stage
    }, &result) == ESP_OK);
    free(stage);
}

void host_command_tests(claw_app_service_handle_t apps, claw_lua_runtime_handle_t runtime, const char *root)
{
    install_fixture(apps, root, "foreground", "ipc_ui_test");
    install_fixture(apps, root, "background", "ipc_peer_test");
    const claw_execution_context_t launch = {.source = CLAW_EXECUTION_SERVICE, .principal = "test-launcher"};
    const claw_execution_context_t native = {.source = CLAW_EXECUTION_ROUTER, .principal = "ipc-test-native"};
    claw_app_command_source_t source = {.host = &native, .rule = "wrong"};
    claw_lua_job_id_t ui, peer;
    claw_app_command_id_t command;
    assert(claw_app_service_start(apps, "ipc_ui_test", NULL, false, &launch, ui) == ESP_OK);
    assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{}", command) == ESP_ERR_NOT_ALLOWED);
    source.rule = "ipc_test";
    assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{\"origin\":\"router\"}", command) == ESP_OK);
    assert(claw_app_service_start(apps, "ipc_peer_test", NULL, false, &launch, peer) == ESP_OK);
    for (int i = 0; i < 2; i++) {
        claw_lua_job_snapshot_t result;
        assert(claw_lua_runtime_wait(runtime, i ? peer : ui, &launch, 5000, &result) == ESP_OK);
        if (result.status != CLAW_LUA_JOB_DONE) {
            fprintf(stderr, "App IPC: %s\n", result.json);
        }
        assert(result.status == CLAW_LUA_JOB_DONE);
        claw_lua_runtime_snapshot_free(&result);
    }
    char *value = NULL;
    assert(claw_app_service_command_result(apps, &source, command, &value) == ESP_OK);
    assert(strstr(value, "\"replied\"") && strstr(value, "\"router\"")); free(value);
    assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{}", NULL) == ESP_ERR_NOT_FOUND);
    assert(claw_app_service_start(apps, "ipc_ui_test", "{\"hold\":true}", false, &launch, ui) == ESP_OK);
    assert(claw_app_service_start(apps, "ipc_ui_test", NULL, false, &launch, peer) == CLAW_LUA_ERR_BUSY);
    const claw_execution_context_t other = {.source = CLAW_EXECUTION_MCP, .principal = "other-mcp", .session_id = 41};
    assert(claw_app_service_start(apps, "ipc_ui_test", NULL, true, &other, peer) == CLAW_LUA_ERR_BUSY);
    assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{}", command) == ESP_OK);
    for (unsigned n = 1; n < CLAW_IPC_DEFAULT_DEPTH; ++n) {
        assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{}", NULL) == ESP_OK);
    }
    assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{}", NULL) == CLAW_LUA_ERR_BUSY);
    assert(claw_lua_runtime_cancel(runtime, ui, &launch) == ESP_OK);
    claw_lua_job_snapshot_t ended;
    assert(claw_lua_runtime_wait(runtime, ui, &launch, 3000, &ended) == ESP_OK && ended.status == CLAW_LUA_JOB_STOPPED);
    claw_lua_runtime_snapshot_free(&ended);
    assert(claw_app_service_start(apps, "ipc_ui_test", "{\"consume_without_reply\":true}", true, &launch, ui) == ESP_OK);
    assert(claw_app_service_command_result(apps, &source, command, &value) == ESP_OK && strstr(value, "not_delivered"));
    free(value);
    assert(claw_app_service_send_command(apps, &source, "ipc_ui_test", "ping", "{}", command) == ESP_OK);
    assert(claw_lua_runtime_wait(runtime, ui, &launch, 3000, &ended) == ESP_OK && ended.status == CLAW_LUA_JOB_DONE);
    claw_lua_runtime_snapshot_free(&ended);
    assert(claw_app_service_command_result(apps, &source, command, &value) == ESP_OK && strstr(value, "unknown"));
    free(value);
    assert(claw_app_service_remove(apps, "ipc_ui_test", NULL) == ESP_OK);
    assert(claw_app_service_remove(apps, "ipc_peer_test", NULL) == ESP_OK);
    puts("App IPC: direct and native allowlists, instance-bound replies, background and offline passed");
}
