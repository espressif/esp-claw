/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Device smoke test for the real router/Lua path; no capability registry.
#include "claw_event_router.h"
#include "claw_lua_module.h"
#include "claw_paths.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    claw_event_router_handle_t router;
    claw_lua_runtime_handle_t runtime;
    SemaphoreHandle_t completed;
    claw_event_router_result_t result;
    wl_handle_t storage;
} smoke_t;
static smoke_t *s_smoke;
static int list_rules(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    char *json = NULL;
    esp_err_t err = claw_event_router_list_rules_json(s_smoke->router, &json);
    if (err == ESP_OK)
        puts(json);
    claw_event_router_free_buffer(json);
    return err == ESP_OK ? 0 : 1;
}
static void completed(const claw_event_t *event, const claw_event_router_result_t *result, const claw_execution_context_t *execution, void *ctx)
{
    (void)execution;
    (void)event;
    smoke_t *smoke = ctx;
    smoke->result = *result;
    xSemaphoreGive(smoke->completed);
}
void app_main(void)
{
    smoke_t *smoke = calloc(1, sizeof(*smoke));
    assert(smoke);
    s_smoke = smoke;
    smoke->completed = xSemaphoreCreateCounting(1, 0);
    assert(smoke->completed);
    const esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = false, .max_files = 8, .allocation_unit_size = 4096};
    ESP_ERROR_CHECK(esp_vfs_fat_spiflash_mount_ro("/system", "system", &mount));
    ESP_ERROR_CHECK(esp_vfs_fat_spiflash_mount_rw_wl("/data", "storage", &mount, &smoke->storage));
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_SYSTEM, "/system"));
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_DATA, "/data"));
    claw_lua_runtime_config_t *lua = calloc(1, sizeof(*lua));
    assert(lua);
    *lua = (claw_lua_runtime_config_t){.max_jobs = 8,
                                       .max_concurrent = 2,
                                       .max_script_bytes = 65536,
                                       .max_args_bytes = 65536,
                                       .max_vm_bytes = 512 * 1024,
                                       .max_result_bytes = 32768,
                                       .max_inline_result_bytes = 4096,
                                       .log_bytes = 1024,
                                       .result_storage_bytes = 65536,
                                       .result_ttl_seconds = 600,
                                       .default_timeout_ms = 1000,
                                       .max_nested_depth = 4,
                                       .task_stack_bytes = 16384,
                                       .system_root = claw_paths_get(CLAW_PATH_SYSTEM),
                                       .data_root = claw_paths_get(CLAW_PATH_DATA),
                                       .results_dir = "/data/runtime/results"};
    ESP_ERROR_CHECK(claw_lua_runtime_create(lua, &smoke->runtime));
    free(lua);
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = smoke->runtime;
    config.rules_path = "/data/router/rules.json";
    config.recovery_rules_path = "/system/rules.json";
    config.on_result = completed;
    config.user_ctx = smoke;
    ESP_ERROR_CHECK(claw_event_router_create(&config, &smoke->router));
    ESP_ERROR_CHECK(claw_lua_runtime_start(smoke->runtime));
    ESP_ERROR_CHECK(claw_event_router_start(smoke->router));
    const esp_console_config_t console = {.max_cmdline_length = 512, .max_cmdline_args = 4};
    ESP_ERROR_CHECK(esp_console_init(&console));
    const esp_console_cmd_t command = {
        .command = "router_list", .help = "List typed Lua routing rules", .func = list_rules};
    ESP_ERROR_CHECK(esp_console_cmd_register(&command));
    int result;
    ESP_ERROR_CHECK(esp_console_run("router_list", &result));
    assert(result == 0);
    claw_event_t *event = calloc(1, sizeof(*event));
    assert(event);
    strcpy(event->source, "smoke");
    strcpy(event->event_type, "test");
    event->payload_json = "{\"value\":7}";
    const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "smoke"};
    ESP_ERROR_CHECK(claw_event_router_publish(smoke->router, event, &ctx));
    free(event);
    assert(xSemaphoreTake(smoke->completed, pdMS_TO_TICKS(5000)) == pdTRUE);
    assert(smoke->result.last_error == ESP_OK && smoke->result.action_count == 1 && smoke->result.matched_rules == 1);
    assert(claw_event_router_add_rule_json(
               smoke->router, "{\"id\":\"legacy\",\"actions\":[{\"type\":\"call_cap\"}]}") == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(claw_event_router_stop(smoke->router, 5000));
    ESP_ERROR_CHECK(claw_lua_runtime_stop(smoke->runtime, 5000));
    ESP_ERROR_CHECK(claw_lua_runtime_delete(smoke->runtime));
    ESP_ERROR_CHECK(claw_event_router_delete(smoke->router));
    ESP_ERROR_CHECK(esp_console_deinit());
    vSemaphoreDelete(smoke->completed);
    ESP_ERROR_CHECK(esp_vfs_fat_spiflash_unmount_rw_wl("/data", smoke->storage));
    ESP_ERROR_CHECK(esp_vfs_fat_spiflash_unmount_ro("/system", "system"));
    free(smoke);
    s_smoke = NULL;
    ESP_LOGI("router_smoke", "PASS: CLI, SYSTEM script, DATA rules, dispatch and drain");
}
