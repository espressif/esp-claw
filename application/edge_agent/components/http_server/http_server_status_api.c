/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>

#include "http_server_priv.h"
#include "claw_paths.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"

#define STATUS_US_PER_S 1000000
#define STATUS_DISK_CACHE_TTL_US (30ULL * STATUS_US_PER_S)
#define STATUS_QUERY_BUF_BYTES 64
#define STATUS_CPU_COUNTERS (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && !CONFIG_FREERTOS_SMP)
#define STATUS_ARRAY_LEN(array) (sizeof(array) / sizeof((array)[0]))
#define SKILLS_RELOAD_BODY_MAX_BYTES 8192

#if STATUS_CPU_COUNTERS && portNUM_PROCESSORS > 1
#include "esp_ipc.h"
#endif

// Same names as the Lua system.info() reset reasons.
static const struct {
    esp_reset_reason_t reason;
    const char *name;
} s_reset_reasons[] = {
    {ESP_RST_POWERON, "power_on"},
    {ESP_RST_EXT, "external"},
    {ESP_RST_SW, "software"},
    {ESP_RST_PANIC, "panic"},
    {ESP_RST_INT_WDT, "interrupt_watchdog"},
    {ESP_RST_TASK_WDT, "task_watchdog"},
    {ESP_RST_WDT, "watchdog"},
    {ESP_RST_DEEPSLEEP, "deep_sleep"},
    {ESP_RST_BROWNOUT, "brownout"},
    {ESP_RST_SDIO, "sdio"},
    {ESP_RST_USB, "usb"},
    {ESP_RST_JTAG, "jtag"},
    {ESP_RST_EFUSE, "efuse"},
    {ESP_RST_PWR_GLITCH, "power_glitch"},
    {ESP_RST_CPU_LOCKUP, "cpu_lockup"},
};

static const char *status_reset_reason(void)
{
    esp_reset_reason_t reason = esp_reset_reason();
    for (size_t i = 0; i < STATUS_ARRAY_LEN(s_reset_reasons); i++) {
        if (s_reset_reasons[i].reason == reason) {
            return s_reset_reasons[i].name;
        }
    }
    return "unknown";
}

/* DATA capacity is slower than heap/Wi-Fi reads; cache it for the live status poll. */
static struct {
    bool valid;
    int64_t sampled_us;
    uint64_t total_bytes;
    uint64_t free_bytes;
} s_disk_cache;

static bool status_query_wants_fresh(httpd_req_t *req)
{
    char query[STATUS_QUERY_BUF_BYTES];
    char value[8];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    if (httpd_query_key_value(query, "fresh", value, sizeof(value)) != ESP_OK) {
        return false;
    }
    return value[0] == '1' && value[1] == '\0';
}

static void status_add_disk(cJSON *root, bool force_refresh)
{
    int64_t now_us = esp_timer_get_time();
    bool cache_fresh = s_disk_cache.valid &&
                       (now_us - s_disk_cache.sampled_us) < (int64_t)STATUS_DISK_CACHE_TTL_US;
    if (force_refresh || !cache_fresh) {
        uint64_t total_bytes = 0;
        uint64_t free_bytes = 0;
        if (claw_paths_get_space(CLAW_PATH_DATA, &total_bytes, &free_bytes) == ESP_OK) {
            s_disk_cache.valid = true;
            s_disk_cache.sampled_us = now_us;
            s_disk_cache.total_bytes = total_bytes;
            s_disk_cache.free_bytes = free_bytes;
        } else if (!s_disk_cache.valid) {
            return;
        }
    }

    cJSON *disk = cJSON_AddObjectToObject(root, "disk");
    if (!disk) {
        return;
    }
    cJSON_AddNumberToObject(disk, "total_bytes", (double)s_disk_cache.total_bytes);
    cJSON_AddNumberToObject(disk, "free_bytes", (double)s_disk_cache.free_bytes);
}

#if STATUS_CPU_COUNTERS
#if portNUM_PROCESSORS > 1
static void status_cpu_noop(void *arg)
{
    (void)arg;
}
#endif

// Cumulative counters in one unit; clients derive usage from the change between two reads, so the device keeps no state.
static void status_add_cpu(cJSON *root)
{
    // Run time is only credited on a context switch; preempt every core so a fully idle core is not read as busy.
#if portNUM_PROCESSORS > 1
    for (BaseType_t core = 0; core < portNUM_PROCESSORS; core++) {
        (void)esp_ipc_call_blocking(core, status_cpu_noop, NULL);
    }
#endif
    cJSON *cpu = cJSON_AddObjectToObject(root, "cpu");
    cJSON *idle = cpu ? cJSON_AddArrayToObject(cpu, "idle") : NULL;
    if (!idle) {
        return;
    }
    cJSON_AddNumberToObject(cpu, "total", (double)portGET_RUN_TIME_COUNTER_VALUE());
    for (BaseType_t core = 0; core < portNUM_PROCESSORS; core++) {
        cJSON_AddItemToArray(idle, cJSON_CreateNumber((double)ulTaskGetIdleRunTimeCounterForCore(core)));
    }
}
#endif

static esp_err_t status_handler(httpd_req_t *req)
{
    http_server_ctx_t *ctx = http_server_ctx();
    http_server_wifi_status_t status = {0};
    esp_err_t err = ctx->services.get_wifi_status(&status);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read Wi-Fi status");
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    http_server_json_add_string(root, "boot_id", ctx->boot_id);
    http_server_json_add_string(root, "firmware_version", esp_app_get_description()->version);
    http_server_json_add_string(root, "board", ctx->board_name ? ctx->board_name : "");
    const http_server_runtime_t *runtime = http_server_runtime_acquire();
    cJSON_AddBoolToObject(root, "runtime_ready", runtime != NULL);
    cJSON *automation = cJSON_AddObjectToObject(root, "automation");
    if (automation) {
        cJSON_AddBoolToObject(automation, "router", runtime && runtime->router);
        cJSON_AddBoolToObject(automation, "scheduler", runtime && runtime->scheduler);
    }
    if (runtime) {
        http_server_runtime_release();
    }
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / STATUS_US_PER_S));
    http_server_json_add_string(root, "reset_reason", status_reset_reason());
    cJSON_AddNumberToObject(root, "tasks", uxTaskGetNumberOfTasks());
    cJSON_AddBoolToObject(root, "wifi_connected", status.wifi_connected);
    http_server_json_add_string(root, "ip", status.ip);
    http_server_json_add_string(root, "sta_ssid", status.sta_ssid);
    http_server_json_add_string(root, "sta_error", status.sta_error == ESP_OK ? "" : esp_err_to_name(status.sta_error));
    cJSON_AddNumberToObject(root, "sta_rssi", status.sta_rssi);
    http_server_json_add_string(root, "storage_base_path", ctx->storage_base_path);
    cJSON_AddBoolToObject(root, "ap_active", status.ap_active);
    http_server_json_add_string(root, "ap_ssid", status.ap_ssid);
    http_server_json_add_string(root, "ap_ip", status.ap_ip);
    http_server_json_add_string(root, "wifi_mode", status.wifi_mode);
    cJSON *memory = cJSON_AddObjectToObject(root, "memory");
    if (memory) {
        cJSON_AddNumberToObject(memory, "internal_total", heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(memory, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(memory, "internal_min_free", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(memory, "internal_largest_block", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(memory, "psram_total", heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
        cJSON_AddNumberToObject(memory, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        cJSON_AddNumberToObject(memory, "http_stack_free", uxTaskGetStackHighWaterMark(NULL));
    }
    status_add_disk(root, status_query_wants_fresh(req));
#if STATUS_CPU_COUNTERS
    status_add_cpu(root);
#endif
    return http_server_send_json_response(req, root);
}

static esp_err_t restart_handler(httpd_req_t *req)
{
    http_server_ctx_t *ctx = http_server_ctx();
    esp_err_t err = ctx->services.restart_device ? ctx->services.restart_device() : ESP_ERR_NOT_SUPPORTED;
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to restart device");
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    http_server_json_add_string(root, "message", "device restart scheduled");
    return http_server_send_json_response(req, root);
}

static esp_err_t reload_skills_handler(httpd_req_t *req)
{
    if (req->content_len > 0) {
        char *body = NULL;
        esp_err_t read_err = http_server_read_body(req, SKILLS_RELOAD_BODY_MAX_BYTES, &body);
        free(body);
        if (read_err != ESP_OK) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(read_err));
        }
    }

    http_server_ctx_t *ctx = http_server_ctx();
    esp_err_t err = ctx->services.reload_skills ? ctx->services.reload_skills() : ESP_ERR_NOT_SUPPORTED;
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_status_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler },
        { .uri = "/api/restart", .method = HTTP_POST, .handler = restart_handler },
        { .uri = "/api/skills/reload", .method = HTTP_POST, .handler = reload_skills_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
