/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_fs.h"
#include "app_runtime.h"
#include "app_ui.h"
#include "claw_hw_board.h"
#include "claw_restart.h"
#include "claw_paths.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include "wifi_manager.h"
#include "time.h"
#include "nvs_flash.h"
#include "http_server.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "esp_system.h"
#include "esp_board_manager_includes.h"
#include "captive_dns.h"
#include "cmd_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app_config.h"
#if CONFIG_APP_FLASH_DISPATCHER
#include "esp_flash_dispatcher.h"
#include "esp_private/esp_sys_event_app_init.h"
#endif

#define APP_ENABLE_MEM_LOG        (0)
#define APP_STOP_TIMEOUT_MS       15000
#define APP_HTTP_RESTART_DELAY_MS 500

static const char *TAG = "app";

static claw_hw_registry_handle_t s_hw_registry;
static wifi_settings_t *s_config;
static app_config_handle_t s_settings;
static app_runtime_handle_t s_runtime;
static claw_restart_handle_t s_restart;
static wifi_manager_handle_t s_wifi;

static esp_err_t app_allocate_runtime_state(void)
{
    if (!s_config) {
        s_config = calloc(1, sizeof(*s_config));
    }
    ESP_RETURN_ON_FALSE(s_config, ESP_ERR_NO_MEM, TAG, "Failed to allocate runtime state");
    return ESP_OK;
}

static void app_free_runtime_state(void)
{
    free(s_config);
    s_config = NULL;
}

static void log_wifi_startup_config(const wifi_settings_t *config)
{
    ESP_LOGI(TAG,
             "Wi-Fi startup STA: ssid=%s pwd_len=%u",
             config->wifi_ssid[0] ? config->wifi_ssid : "(empty)",
             (unsigned)strlen(config->wifi_password));

    ESP_LOGI(TAG,
             "Wi-Fi startup AP: ssid=%s pwd_len=%u behavior=%s",
             config->ap_ssid[0] ? config->ap_ssid : "(auto:mac-suffix)",
             (unsigned)strlen(config->ap_password),
             config->ap_behavior[0] ? config->ap_behavior : "keep");
}

static void on_wifi_event(const wifi_manager_event_t *event, void *user_ctx)
{
    (void)event;
    wifi_manager_handle_t wifi = user_ctx;
    wifi_manager_status_t status;
    if (wifi_manager_get_status(wifi, &status) != ESP_OK) {
        return;
    }
    ESP_LOGI(TAG, "Wi-Fi state: sta_connected=%d ap_active=%d mode=%s ap_ssid=%s",
             status.sta_connected,
             status.ap_active,
             status.mode,
             status.ap_active ? status.ap_ssid : "(none)");

    esp_err_t err = app_ui_set_network_status(wifi, &status);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to update network UI: %s", esp_err_to_name(err));
    }
}

static void main_config_inconsistent(const char *component, void *ctx)
{
    (void)ctx;
    ESP_LOGE(TAG, "Configuration recovery failed for %s; retaining diagnostics and closing runtime admission", component);
    (void)app_config_set_runtime_ready(s_settings, false);
    esp_err_t err = app_runtime_stop(s_runtime, APP_STOP_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Runtime cleanup still pending: %s", esp_err_to_name(err));
    }
}

#define MAIN_WIFI_TX_PERSIST_FIRST (1U << 0)
#define MAIN_WIFI_TX_PREV_VALID    (1U << 1)

static esp_err_t main_prepare_wifi(const void *next, const void *previous, void **tx, void *ctx)
{
    const wifi_settings_t *next_cfg = next;
    const wifi_settings_t *prev_cfg = previous;
    // First enrollment has no fallback network, so persist credentials before switching channels.
    bool persist_first = prev_cfg->wifi_ssid[0] == '\0' && next_cfg->wifi_ssid[0] != '\0';
    bool prev_valid = prev_cfg->ap_behavior[0] != '\0';
    if (!persist_first) {
        esp_err_t err = wifi_manager_apply_settings(ctx, next_cfg, WIFI_MANAGER_APPLY_TEST_AND_RESTORE);
        if (err != ESP_OK) {
            return err;
        }
    }
    uintptr_t flags = (persist_first ? MAIN_WIFI_TX_PERSIST_FIRST : 0U) |
                      (prev_valid ? MAIN_WIFI_TX_PREV_VALID : 0U);
    *tx = (void *)flags;
    return ESP_OK;
}

static esp_err_t main_finish_wifi(void *tx, bool committed, const void *next, const void *previous, void *ctx)
{
    uintptr_t flags = (uintptr_t)tx;
    bool persist_first = (flags & MAIN_WIFI_TX_PERSIST_FIRST) != 0U;
    bool prev_valid = (flags & MAIN_WIFI_TX_PREV_VALID) != 0U;
    esp_err_t err = ESP_OK;
    if (persist_first) {
        if (committed) {
            // Return ESP_OK even if apply queues a background retry so NVS stays consistent.
            esp_err_t apply_err = wifi_manager_apply_settings(ctx, next, WIFI_MANAGER_APPLY_DIRECT);
            if (apply_err != ESP_OK) {
                ESP_LOGW(TAG, "Initial Wi-Fi apply deferred for background retry: %s", esp_err_to_name(apply_err));
            }
        }
    } else if (!committed && prev_valid) {
        const wifi_settings_t *prev_cfg = previous;
        esp_err_t rollback_err = wifi_manager_apply_settings(ctx, prev_cfg, WIFI_MANAGER_APPLY_DIRECT);
        if (rollback_err != ESP_OK) {
            if (prev_cfg->wifi_ssid[0] != '\0') {
                ESP_LOGW(TAG, "Wi-Fi rollback after NVS failure deferred for retry: %s", esp_err_to_name(rollback_err));
            } else {
                ESP_LOGE(TAG, "Wi-Fi AP rollback after NVS failure failed: %s", esp_err_to_name(rollback_err));
                err = rollback_err;
            }
        }
    }
    return err;
}

static esp_err_t main_apply_time(const void *next, const void *previous, void *ctx)
{
    (void)previous; (void)ctx;
    const time_settings_t *config = next;
    if (setenv("TZ", config->time_timezone, 1) != 0) {
        return ESP_ERR_NO_MEM;
    }
    tzset();
    return app_runtime_time_changed(s_runtime);
}

static esp_err_t main_get_wifi_status(http_server_wifi_status_t *status)
{
    ESP_RETURN_ON_FALSE(status, ESP_ERR_INVALID_ARG, TAG, "status is NULL");

    wifi_manager_status_t wifi_status;
    ESP_RETURN_ON_ERROR(wifi_manager_get_status(s_wifi, &wifi_status), TAG, "Read Wi-Fi status");
    status->wifi_connected = wifi_status.sta_connected;
    status->sta_error = wifi_status.sta_error;
    status->ap_active = wifi_status.ap_active;
    strlcpy(status->ip, wifi_status.sta_ip, sizeof(status->ip));
    strlcpy(status->sta_ssid, wifi_status.sta_ssid, sizeof(status->sta_ssid));
    status->sta_rssi = wifi_status.sta_rssi;
    strlcpy(status->ap_ssid, wifi_status.ap_ssid, sizeof(status->ap_ssid));
    strlcpy(status->ap_ip, wifi_status.ap_ip, sizeof(status->ap_ip));
    strlcpy(status->wifi_mode, wifi_status.mode, sizeof(status->wifi_mode));
    return ESP_OK;
}

static esp_err_t main_prepare_restart(void *ctx)
{
    (void)ctx;
    return s_runtime ? app_runtime_stop(s_runtime, APP_STOP_TIMEOUT_MS) : ESP_OK;
}

// The settings page restart replaces any restart scheduled later by a script.
static esp_err_t main_restart_device(void)
{
    esp_err_t err = claw_restart_replace(s_restart, APP_HTTP_RESTART_DELAY_MS, "settings page");
    return err == ESP_ERR_INVALID_STATE ? ESP_OK : err; // A restart that cannot be replaced is already on its way
}

static esp_err_t main_reload_skills(void)
{
    return app_runtime_reload_skills(s_runtime);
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

static esp_err_t init_timezone(const char *timezone)
{
    esp_err_t ret = ESP_OK;

    ESP_GOTO_ON_FALSE(timezone && timezone[0] != '\0', ESP_ERR_INVALID_ARG, tz_default, TAG,
                      "Timezone is empty.");
    ESP_GOTO_ON_FALSE(setenv("TZ", timezone, 1) == 0, ESP_FAIL, tz_default, TAG,
                      "Failed to set TZ env");
    tzset();
    ESP_LOGI(TAG, "Timezone set to %s", timezone);
    return ESP_OK;

tz_default:
    assert(setenv("TZ", "CST-8", 1) == 0);
    tzset();
    ESP_LOGI(TAG, "Timezone set to default: CST-8");
    return ret;
}

#if APP_ENABLE_MEM_LOG

#include "esp_gmf_oal_sys.h"

void print_memory_info(const char *tag)
{
    // Get basic heap memory information
    size_t free_heap = esp_get_free_heap_size();
    size_t min_free_heap = esp_get_minimum_free_heap_size();

    // Get memory region information
    size_t total_internal = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    size_t free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t largest_free_internal = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

    size_t total_spiram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t free_spiram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t largest_free_spiram = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);

    size_t total_dma = heap_caps_get_total_size(MALLOC_CAP_DMA);
    size_t free_dma = heap_caps_get_free_size(MALLOC_CAP_DMA);

    // FreeRTOS heap information
    size_t free_rtos_heap = xPortGetFreeHeapSize();
    size_t min_free_rtos_heap = xPortGetMinimumEverFreeHeapSize();

    // Calculate usage percentage
    size_t used_heap = total_internal - free_internal;
    float usage_percent = total_internal > 0 ? (float)used_heap * 100.0f / total_internal : 0.0f;

    // Print header
    ESP_LOGI(tag, "╔══════════════════════════════════════════════════════════════╗");
    ESP_LOGI(tag, "║              Memory Detail Report                            ║");
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");

    // Overall heap memory information
    ESP_LOGI(tag, "║ Overall Heap Memory:                                         ║");
    ESP_LOGI(tag, "║   Current Free Heap:     %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)free_heap, free_heap / 1024.0f);
    ESP_LOGI(tag, "║   Min Free Ever:         %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)min_free_heap, min_free_heap / 1024.0f);
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");

    // Internal memory region (SRAM)
    ESP_LOGI(tag, "║ Internal Memory (SRAM):                                      ║");
    ESP_LOGI(tag, "║   Total Capacity:        %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)total_internal, total_internal / 1024.0f);
    ESP_LOGI(tag, "║   Used:                  %8" PRIu32 " bytes (%6.1f KB) [%5.1f%%] ║",
             (uint32_t)used_heap, used_heap / 1024.0f, usage_percent);
    ESP_LOGI(tag, "║   Free:                  %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)free_internal, free_internal / 1024.0f);
    ESP_LOGI(tag, "║   Largest Free Block:    %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)largest_free_internal, largest_free_internal / 1024.0f);

    // SPI RAM region (if exists)
    if (total_spiram > 0) {
        ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
        ESP_LOGI(tag, "║ SPI RAM Memory:                                              ║");
        ESP_LOGI(tag, "║   Total Capacity:        %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)total_spiram, total_spiram / 1024.0f);
        ESP_LOGI(tag, "║   Free:                  %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)free_spiram, free_spiram / 1024.0f);
        ESP_LOGI(tag, "║   Largest Free Block:    %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)largest_free_spiram, largest_free_spiram / 1024.0f);
    }

    // DMA memory region
    if (total_dma > 0) {
        ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
        ESP_LOGI(tag, "║ DMA Memory:                                                  ║");
        ESP_LOGI(tag, "║   Total Capacity:        %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)total_dma, total_dma / 1024.0f);
        ESP_LOGI(tag, "║   Free:                  %8" PRIu32 " bytes (%6.1f KB)          ║",
                 (uint32_t)free_dma, free_dma / 1024.0f);
    }

    // FreeRTOS heap information
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
    ESP_LOGI(tag, "║ FreeRTOS Heap:                                               ║");
    ESP_LOGI(tag, "║   Current Free:          %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)free_rtos_heap, free_rtos_heap / 1024.0f);
    ESP_LOGI(tag, "║   Min Free Ever:         %8" PRIu32 " bytes (%6.1f KB)          ║",
             (uint32_t)min_free_rtos_heap, min_free_rtos_heap / 1024.0f);

    // Memory health status
    ESP_LOGI(tag, "╠══════════════════════════════════════════════════════════════╣");
    if (free_heap < 10 * 1024) {
        ESP_LOGW(tag, "║ WARNING: Free memory below 10KB, possible memory leak!       ║");
    } else if (free_heap < 50 * 1024) {
        ESP_LOGW(tag, "║ CAUTION: Free memory below 50KB, monitor usage carefully     ║");
    } else {
        ESP_LOGI(tag, "║ Status: OK                                                   ║");
    }

    // Footer
    ESP_LOGI(tag, "╚══════════════════════════════════════════════════════════════╝");
}

static void memory_monitor_task(void *arg)
{
    (void)arg;
#define PERF_REPORT_INTERVAL_MS 5000

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(PERF_REPORT_INTERVAL_MS));

        esp_gmf_oal_sys_get_real_time_stats(PERF_REPORT_INTERVAL_MS, 0);
        print_memory_info(TAG);

        ESP_LOGI(TAG, "=====================================================\n");
    }
}
#endif

#if CONFIG_APP_FLASH_DISPATCHER
// Register before board pre-app handlers (e.g. mosaico_iris_start at 250) so all
// PSRAM-stacked tasks are protected when XIP from PSRAM and auto-suspend are off.
ESP_PRE_APP_MAIN_HANDLER_REGISTER(app_flash_dispatcher_pre_init, 220)
{
    (void)user_arg;
    (void)ctx;
    const esp_flash_dispatcher_config_t flash_dispatcher_cfg = {
        .task_stack_size = CONFIG_APP_FLASH_DISPATCHER_STACK_SIZE,
        .task_priority = 10,
        .task_core_id = tskNO_AFFINITY,
        .queue_size = 1,
    };
    return esp_flash_dispatcher_init(&flash_dispatcher_cfg);
}
#endif

void app_main(void)
{
    esp_log_level_set("esp-x509-crt-bundle", ESP_LOG_WARN);
    esp_log_level_set("http_reuse", ESP_LOG_WARN);

    ESP_LOGI(TAG, "Starting app");
    if (init_nvs() != ESP_OK) {
        return;
    }
    ESP_ERROR_CHECK(app_allocate_runtime_state());
    ESP_ERROR_CHECK(app_config_create(&(app_config_options_t) {
        .on_inconsistent = main_config_inconsistent
    }, &s_settings));
    const app_config_ops_t time_ops = {
        .apply = main_apply_time,
    };
    ESP_ERROR_CHECK(app_config_bind(s_settings, "time", &time_ops, NULL));
    esp_err_t config_err = app_config_read(s_settings, "wifi", s_config, sizeof(*s_config));
    if (config_err == ESP_OK) {
        config_err = settings_schema_validate(&wifi_settings_schema, s_config, NULL);
    }
    if (config_err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi settings unavailable; retaining stored data and opening recovery AP");
        memset(s_config, 0, sizeof(*s_config));
        strcpy(s_config->ap_behavior, "keep");
    }
    time_settings_t timezone;
    if (app_config_read(s_settings, "time", &timezone, sizeof(timezone)) == ESP_OK) {
        init_timezone(timezone.time_timezone);
    }
    ESP_ERROR_CHECK(claw_hw_registry_create(&s_hw_registry));
    ESP_ERROR_CHECK(claw_hw_board_init(s_hw_registry));
    ESP_ERROR_CHECK(esp_board_manager_init());
    ESP_ERROR_CHECK(app_fs_init());

    /* Publish the resolved storage roots so any component can compose paths
     * without knowing whether data lives on flash or an SD card. */
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_DATA, app_fs_storage_base_path()));
    ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_SYSTEM, app_fs_system_base_path()));
    if (app_fs_ramfs_base_path()) {
        ESP_ERROR_CHECK(claw_paths_set(CLAW_PATH_TEMP, app_fs_ramfs_base_path()));
    }
    ESP_ERROR_CHECK(claw_paths_set_space_provider(CLAW_PATH_DATA,
                                                  app_fs_get_storage_space,
                                                  NULL));

    wifi_manager_config_t wifi_config = WIFI_MANAGER_DEFAULT_CONFIG();
    wifi_config.ap_ssid_prefix = CONFIG_APP_WIFI_AP_SSID_PREFIX;
    wifi_config.ap_channel = CONFIG_APP_WIFI_AP_CHANNEL;
    wifi_config.ap_max_conn = CONFIG_APP_WIFI_AP_MAX_CONN;
    ESP_ERROR_CHECK(wifi_manager_create(&wifi_config, &s_wifi));
    const app_config_ops_t wifi_ops = {
        .prepare = main_prepare_wifi,
        .finish = main_finish_wifi,
    };
    ESP_ERROR_CHECK(app_config_bind(s_settings, "wifi", &wifi_ops, s_wifi));

    ESP_ERROR_CHECK(claw_restart_create(&(claw_restart_config_t) {
        .prepare = main_prepare_restart,
    }, &s_restart));
    ESP_ERROR_CHECK(app_runtime_create(&(app_runtime_config_t) {
        .settings = s_settings,
        .hardware = s_hw_registry,
        .restart = s_restart,
        .wifi = s_wifi,
    }, &s_runtime));
    ESP_ERROR_CHECK(app_ui_start(s_runtime, s_settings));

    ESP_ERROR_CHECK(http_server_init(&(http_server_config_t) {
        .storage_base_path = app_fs_storage_base_path(),
        .system_base_path = app_fs_system_base_path(),
        .board_name = CONFIG_ESP_BOARD_NAME,
        .settings = s_settings,
        .services = {
            .get_wifi_status = main_get_wifi_status,
            .restart_device = main_restart_device,
            .reload_skills = main_reload_skills,
        },
        .runtime = app_runtime_http_lease(s_runtime),
    }));
    ESP_ERROR_CHECK(wifi_manager_add_listener(s_wifi, on_wifi_event, s_wifi));

    log_wifi_startup_config(s_config);

    esp_err_t wifi_err = wifi_manager_start(s_wifi, s_config);
    if (wifi_err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(wifi_err));
    } else {
        ESP_ERROR_CHECK(http_server_start());
        if (captive_dns_start(&(captive_dns_config_t) {
        .ap_netif = wifi_manager_get_ap_netif(s_wifi),
            .configure_dhcp_dns = true,
        }) != ESP_OK) {
            ESP_LOGW(TAG, "Captive DNS could not start, portal pop-up disabled");
        }

        wifi_manager_status_t status;
        ESP_ERROR_CHECK(wifi_manager_get_status(s_wifi, &status));
        if (status.sta_configured && !status.sta_connected) {
            ESP_LOGI(TAG, "Wi-Fi STA connection continuing in background");
        }
        if (status.ap_active) {
            const char *portal_auth = s_config->ap_password[0] ? "wpa2" : "open";
            ESP_LOGW(TAG,
                     "*** Provisioning portal: SSID=\"%s\" (auth=%s) IP=%s URL=http://%s/ ***",
                     status.ap_ssid,
                     portal_auth,
                     status.ap_ip,
                     status.ap_ip);
        }
    }

    esp_err_t runtime_err = app_runtime_start(s_runtime);
    if (runtime_err != ESP_OK) {
        // Configuration and diagnostics must still work if even cleanup could not start.
        ESP_LOGE(TAG, "Runtime unavailable (%s); retaining configuration/diagnostic server", esp_err_to_name(runtime_err));
    }
#if CONFIG_CLAW_IM_LOCAL
    if (runtime_err == ESP_OK) {
        esp_err_t webim_err = http_server_webim_bind_im();
        if (webim_err != ESP_OK) {
            ESP_LOGE(TAG, "Web IM callback unavailable: %s", esp_err_to_name(webim_err));
        }
    }
#endif

#if CONFIG_APP_ENABLE_CLI
    if (runtime_err == ESP_OK) {
        register_wifi_command(s_settings, s_wifi);
    }
#endif

#if APP_ENABLE_MEM_LOG
    xTaskCreate(memory_monitor_task, "mem_mon", 4096, NULL, 1, NULL);
#endif

    app_free_runtime_state();
}
