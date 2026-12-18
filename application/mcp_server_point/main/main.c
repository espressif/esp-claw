/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_hw_registry.h"
#include "claw_lua_module_registry.h"
#include "claw_lua_runtime.h"
#include "claw_mcp_service.h"
#include "claw_paths.h"
#include "lua_module_json.h"
#include "lua_module_mcp_server.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "lua_module_thread.h"
#include "mcp_mdns.h"
#include "esp_check.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include "wifi_manager.h"
#include "wear_levelling.h"
#include "nvs_flash.h"
#include "esp_vfs_fat.h"
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app_config.h"

#include "mcp_point_tools.h"

#define APP_FATFS_PARTITION_LABEL "storage"
#define APP_SYSTEM_BASE_PATH "/system"
#define APP_SYSTEM_PARTITION_LABEL "system"
#define APP_ENABLE_MEM_LOG        (0)
#define APP_PATH_LEN              64
#define APP_WIFI_CONNECT_WAIT_MS  30000

static const char *TAG = "app";

static app_config_t *s_config;

static const char *app_fatfs_base_path = "/fatfs";

static wl_handle_t s_wl_handle = WL_INVALID_HANDLE;

static esp_err_t app_allocate_runtime_state(void)
{
    if (!s_config) {
        s_config = calloc(1, sizeof(*s_config));
    }
    return s_config ? ESP_OK : ESP_ERR_NO_MEM;
}

static void app_free_runtime_state(void)
{
    free(s_config);
    s_config = NULL;
}

static void on_wifi_event(const wifi_manager_event_t *event, void *user_ctx)
{
    (void)event;
    wifi_manager_status_t status;
    if (wifi_manager_get_status(user_ctx, &status) != ESP_OK) {
        return;
    }
    ESP_LOGI(TAG, "Wi-Fi state: sta_connected=%d ap_active=%d mode=%s ap_ssid=%s",
             status.sta_connected,
             status.ap_active,
             status.mode,
             status.ap_active ? status.ap_ssid : "(none)");
}

static esp_err_t start_wifi(const app_config_t *config, wifi_manager_handle_t *out)
{
    wifi_settings_t *settings = calloc(1, sizeof(*settings));
    ESP_RETURN_ON_FALSE(settings, ESP_ERR_NO_MEM, TAG, "No memory for Wi-Fi settings");
    esp_err_t err = ESP_OK;
    if (strlcpy(settings->wifi_ssid, config->wifi_ssid, sizeof(settings->wifi_ssid)) >= sizeof(settings->wifi_ssid) ||
            strlcpy(settings->wifi_password, config->wifi_password, sizeof(settings->wifi_password)) >=
            sizeof(settings->wifi_password)) {
        err = ESP_ERR_INVALID_SIZE;
        ESP_LOGE(TAG, "Stored Wi-Fi credentials are too long");
    }
    strlcpy(settings->ap_behavior, "keep", sizeof(settings->ap_behavior));
    wifi_manager_config_t wifi_config = WIFI_MANAGER_DEFAULT_CONFIG();
    wifi_config.ap_ssid_prefix = CONFIG_APP_WIFI_AP_SSID_PREFIX;
    wifi_config.ap_channel = CONFIG_APP_WIFI_AP_CHANNEL;
    wifi_config.ap_max_conn = CONFIG_APP_WIFI_AP_MAX_CONN;
    wifi_manager_handle_t wifi = NULL;
    if (err == ESP_OK) {
        err = wifi_manager_create(&wifi_config, &wifi);
    }
    if (err == ESP_OK) {
        err = wifi_manager_add_listener(wifi, on_wifi_event, wifi);
    }
    if (err == ESP_OK) {
        err = wifi_manager_start(wifi, settings);
    }
    free(settings);
    if (err != ESP_OK && wifi) {
        wifi_manager_delete(wifi);
        wifi = NULL;
    }
    *out = wifi;
    return err;
}

static esp_err_t init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS initialization failed (%s); storage preserved, startup stopped. "
                 "Restore a compatible NVS backup or perform an explicit device recovery.",
                 esp_err_to_name(err));
    }
    return err;
}

static esp_err_t init_fatfs(void)
{
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 4096,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    esp_err_t err;

    err = esp_vfs_fat_spiflash_mount_rw_wl(app_fatfs_base_path,
                                           APP_FATFS_PARTITION_LABEL,
                                           &mount_config,
                                           &s_wl_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount FATFS: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_vfs_fat_info(app_fatfs_base_path, &total, &free_bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to query FATFS info: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "FATFS mounted total=%u used=%u",
                 (unsigned int)total,
                 (unsigned int)(total - free_bytes));
    }

    return ESP_OK;
}

// Network-only point: the Lua runtime plus the modules used by the packaged MCP scripts.
static esp_err_t start_lua_runtime(claw_hw_registry_handle_t hw_registry, claw_lua_runtime_handle_t *out)
{
    static char results_dir[APP_PATH_LEN];
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "lua_results", results_dir, sizeof(results_dir)), TAG,
                        "Lua results path too long");
    claw_lua_runtime_config_t config = CLAW_LUA_RUNTIME_DEFAULT_CONFIG();
    config.system_root = claw_paths_get(CLAW_PATH_SYSTEM);
    config.data_root = claw_paths_get(CLAW_PATH_DATA);
    config.results_dir = results_dir;
    config.hw_registry = hw_registry;
    return claw_lua_runtime_create(&config, out);
}

static esp_err_t add_package_paths(claw_lua_runtime_handle_t runtime)
{
    static const char *const builtin[] = {"scripts/builtin", "scripts/builtin/lib"};
    char path[APP_PATH_LEN];
    for (size_t i = 0; i < sizeof(builtin) / sizeof(builtin[0]); ++i) {
        ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_SYSTEM, builtin[i], path, sizeof(path)), TAG, "Package path");
        ESP_RETURN_ON_ERROR(claw_lua_runtime_add_package_path(runtime, path), TAG, "Add package path");
    }
    return ESP_OK;
}

static esp_err_t install_lua_modules(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t mcp_server)
{
    const struct {
        const claw_lua_module_desc_t *desc;
        void *ctx;
    } modules[] = {
        {&lua_module_thread_desc, NULL},
        {&lua_module_json_desc, NULL},
        {&lua_module_storage_desc, NULL},
        {&lua_module_mcp_server_desc, mcp_server},
    };
    claw_lua_module_registry_handle_t registry = NULL;
    esp_err_t err = claw_lua_module_registry_create(&registry);
    for (size_t i = 0; err == ESP_OK && i < sizeof(modules) / sizeof(modules[0]); ++i) {
        err = claw_lua_module_registry_add(registry, modules[i].desc, modules[i].ctx);
    }
    if (err == ESP_OK) {
        err = lua_module_runtime_register(runtime);
    }
    if (err == ESP_OK) {
        err = claw_lua_module_registry_install(registry, runtime);
    }
    claw_lua_module_registry_delete(registry);
    return err;
}

static esp_err_t start_mcp_point(claw_hw_registry_handle_t hw_registry)
{
    static claw_lua_runtime_handle_t s_runtime;
    static mcp_mdns_handle_t s_discovery;
    static claw_mcp_service_handle_t s_mcp;
    ESP_RETURN_ON_ERROR(start_lua_runtime(hw_registry, &s_runtime), TAG, "Create Lua runtime");
    ESP_RETURN_ON_ERROR(add_package_paths(s_runtime), TAG, "Lua package paths");
    const mcp_mdns_config_t discovery = MCP_MDNS_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(mcp_mdns_create(&discovery, &s_discovery), TAG, "Create MCP discovery");
    const claw_mcp_service_config_t mcp = {.runtime = s_runtime, .discovery = s_discovery};
    ESP_RETURN_ON_ERROR(claw_mcp_service_create(&mcp, &s_mcp), TAG, "Create MCP service");
    const mcp_server_settings_t enabled = {.mcp_server_enabled = "true"};
    ESP_RETURN_ON_ERROR(claw_mcp_service_apply_settings(s_mcp, &enabled), TAG, "Enable MCP service");
    claw_service_ref_handle_t ref = claw_mcp_service_get_ref(s_mcp);
    ESP_RETURN_ON_ERROR(install_lua_modules(s_runtime, ref), TAG, "Install Lua modules");
    ESP_RETURN_ON_ERROR(claw_lua_runtime_start(s_runtime), TAG, "Start Lua runtime");
    claw_mcp_server_handle_t server = claw_service_ref_acquire(ref);
    ESP_RETURN_ON_FALSE(server, ESP_ERR_INVALID_STATE, TAG, "MCP server unavailable");
    esp_err_t err = mcp_point_tools_register(server);
    if (err == ESP_OK) {
        err = claw_mcp_server_start(server);
    }
    claw_service_ref_release(ref);
    return err;
}

#if APP_ENABLE_MEM_LOG

static void print_task_stack_info(void)
{
#ifdef CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    static TaskStatus_t s_task_status_snapshot[24];
    UBaseType_t count = uxTaskGetSystemState(s_task_status_snapshot,
                                             sizeof(s_task_status_snapshot) / sizeof(s_task_status_snapshot[0]),
                                             NULL);

    for (UBaseType_t i = 0; i < count; i++) {
        ESP_LOGI(TAG,
                 "Task %s  %u",
                 s_task_status_snapshot[i].pcTaskName,
                 s_task_status_snapshot[i].usStackHighWaterMark);
    }
#endif
}

/* Periodic task: print internal free, minimum free, and PSRAM free every 20s */
static void memory_monitor_task(void *arg)
{
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        size_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t internal_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        ESP_LOGI(TAG, "Memory: internal_free=%u bytes, internal_min_free=%u bytes, psram_free=%u bytes",
                 (unsigned)internal_free, (unsigned)internal_min, (unsigned)psram_free);
        print_task_stack_info();
    }
}

#endif

void app_main(void)
{
    esp_log_level_set("esp-x509-crt-bundle", ESP_LOG_WARN);

    ESP_LOGI(TAG, "Starting app");
    if (init_nvs() != ESP_OK) {
        return;
    }
    ESP_ERROR_CHECK(app_allocate_runtime_state());
    ESP_ERROR_CHECK(app_config_load(s_config));
    ESP_ERROR_CHECK(init_fatfs());
    static wifi_manager_handle_t s_wifi;
    esp_err_t wifi_err = start_wifi(s_config, &s_wifi);
    if (wifi_err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(wifi_err));
    } else {
        wifi_manager_status_t status;
        if (s_config->wifi_ssid[0] != '\0') {
            if (wifi_manager_wait_connected(s_wifi, APP_WIFI_CONNECT_WAIT_MS) == ESP_OK) {
                ESP_ERROR_CHECK(wifi_manager_get_status(s_wifi, &status));
                ESP_LOGI(TAG, "Wi-Fi STA ready: %s", status.sta_ip);
            } else {
                ESP_LOGW(TAG, "STA could not connect, dropped to AP fallback");
            }
        }

        ESP_ERROR_CHECK(wifi_manager_get_status(s_wifi, &status));
        ESP_LOGI(TAG, "Wi-Fi status: sta_connected=%d sta_ip=%s ap_active=%d ap_ssid=%s ap_ip=%s",
                 status.sta_connected,
                 status.sta_ip,
                 status.ap_active,
                 status.ap_ssid,
                 status.ap_ip);
    }

    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_DATA, app_fatfs_base_path));
    const esp_vfs_fat_mount_config_t system_mount = {.format_if_mount_failed = false, .max_files = 8};
    ESP_ERROR_CHECK(esp_vfs_fat_spiflash_mount_ro(APP_SYSTEM_BASE_PATH, APP_SYSTEM_PARTITION_LABEL, &system_mount));
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_SYSTEM, APP_SYSTEM_BASE_PATH));
    /* No board hardware is exposed by this network-only application. */
    static claw_hw_registry_handle_t hw_registry;
    ESP_ERROR_CHECK(claw_hw_registry_create(&hw_registry));
    ESP_ERROR_CHECK(start_mcp_point(hw_registry));

#if APP_ENABLE_MEM_LOG
    /* Start memory monitor: print internal free, min free, PSRAM free every 20s */
    xTaskCreate(memory_monitor_task, "mem_mon", 4096, NULL, 1, NULL);
#endif

    app_free_runtime_state();
}
