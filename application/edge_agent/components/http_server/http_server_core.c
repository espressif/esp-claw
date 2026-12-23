/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include "esp_random.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "http_server";

/* Task-only metadata; mutexes and HTTP transport resources are owned separately. */
static EXT_RAM_BSS_ATTR http_server_ctx_t s_ctx;

static esp_err_t runtime_handler(httpd_req_t *req)
{
    const httpd_uri_t *route = req->user_ctx;
    if (!http_server_runtime_acquire()) {
        if (route->is_websocket) {
            // The connection is already upgraded and the frame is unread; an HTTP reply would corrupt the stream.
            (void)httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
            return ESP_FAIL;
        }
        esp_err_t err = httpd_resp_set_status(req, "503 Service Unavailable");
        return err == ESP_OK ? httpd_resp_sendstr(req, "Application runtime unavailable") : err;
    }
    void *saved = req->user_ctx;
    req->user_ctx = route->user_ctx;
    esp_err_t err = route->handler(req);
    req->user_ctx = saved;
    http_server_runtime_release();
    return err;
}

const http_server_runtime_t *http_server_runtime_acquire(void)
{
    const http_server_runtime_t *runtime = s_ctx.runtime.acquire ? s_ctx.runtime.acquire(s_ctx.runtime.ctx) : NULL;
    if (runtime) {
        atomic_store(&s_ctx.services_view, runtime);
    }
    return runtime;
}

void http_server_runtime_release(void)
{
    s_ctx.runtime.release(s_ctx.runtime.ctx);
}

const http_server_runtime_t *http_server_runtime(void)
{
    return atomic_load(&s_ctx.services_view);
}

esp_err_t http_server_register_runtime_route(httpd_handle_t server, const httpd_uri_t *route)
{
    // route must be a static descriptor: the SDK stores this borrowed context.
    if (!route || !route->handler) {
        return ESP_ERR_INVALID_ARG;
    }
    httpd_uri_t guarded = *route;
    guarded.handler = runtime_handler;
    guarded.user_ctx = (void *)route;
    return httpd_register_uri_handler(server, &guarded);
}

http_server_ctx_t *http_server_ctx(void)
{
    return &s_ctx;
}

esp_err_t http_server_captive_404_handler(httpd_req_t *req, httpd_err_code_t error)
{
    http_server_wifi_status_t status = {0};
    esp_err_t err = s_ctx.services.get_wifi_status ? s_ctx.services.get_wifi_status(&status) : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK || !status.ap_active) {
        return httpd_resp_send_err(req, error, NULL);
    }

    const char *ap_ip = status.ap_ip[0] ? status.ap_ip : "192.168.4.1";
    char location[40];
    snprintf(location, sizeof(location), "http://%s/", ap_ip);

    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, "Open the device settings page");
}

esp_err_t http_server_init(const http_server_config_t *config)
{
    if (!config || !config->storage_base_path || config->storage_base_path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!config->system_base_path || config->system_base_path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!config->settings || !config->services.get_wifi_status || !config->runtime.acquire || !config->runtime.release) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_ctx, 0, sizeof(s_ctx));
    strlcpy(s_ctx.storage_base_path, config->storage_base_path, sizeof(s_ctx.storage_base_path));
    strlcpy(s_ctx.system_base_path, config->system_base_path, sizeof(s_ctx.system_base_path));
    s_ctx.board_name = config->board_name;
    s_ctx.services = config->services;
    s_ctx.settings = config->settings;
    s_ctx.runtime = config->runtime;
    // Identify this server lifetime without persisting state in NVS.
    snprintf(s_ctx.boot_id, sizeof(s_ctx.boot_id), "%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random());
    return ESP_OK;
}

static void http_server_close_fn(httpd_handle_t hd, int sockfd)
{
    (void)hd;
    http_server_webim_ws_fd_remove(sockfd);
    close(sockfd);
}

esp_err_t http_server_start(void)
{
    if (s_ctx.server) {
        return ESP_OK;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.ctrl_port = HTTP_SERVER_CTRL_PORT;
    config.max_uri_handlers = 48;
    config.stack_size = CONFIG_APP_HTTP_TASK_STACK;
    config.max_open_sockets = CONFIG_APP_HTTP_MAX_CLIENTS;
    config.lru_purge_enable = true;

    uint32_t task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= config.stack_size) {
        task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
#endif
    config.task_caps = task_caps;

    config.close_fn = http_server_close_fn;
    config.uri_match_fn = httpd_uri_match_wildcard;

    ESP_RETURN_ON_ERROR(httpd_start(&s_ctx.server, &config), TAG, "Failed to start HTTP server");
    atomic_store(&s_ctx.llm_models_stopping, false);
    ESP_RETURN_ON_ERROR(http_server_register_assets_routes(s_ctx.server), TAG, "Failed to register assets routes");
    ESP_RETURN_ON_ERROR(http_server_register_config_routes(s_ctx.server), TAG, "Failed to register config routes");
    ESP_RETURN_ON_ERROR(http_server_register_llm_routes(s_ctx.server), TAG, "Failed to register LLM routes");
    ESP_RETURN_ON_ERROR(http_server_register_status_routes(s_ctx.server), TAG, "Failed to register status routes");
    ESP_RETURN_ON_ERROR(http_server_register_files_routes(s_ctx.server), TAG, "Failed to register files routes");
#if CONFIG_APP_LUA_MODULE_HTTP_SERVER
    ESP_RETURN_ON_ERROR(http_server_register_lua_app_routes(s_ctx.server), TAG, "Failed to register Lua app routes");
#endif
#if CONFIG_APP_EVENT_ROUTER
    ESP_RETURN_ON_ERROR(http_server_register_automation_routes(s_ctx.server), TAG,
                        "Failed to register automation routes");
#endif
#if CONFIG_APP_PKG
    ESP_RETURN_ON_ERROR(http_server_register_skills_lab_routes(s_ctx.server), TAG, "Failed to register Skills Lab routes");
#endif
    ESP_RETURN_ON_ERROR(http_server_register_wechat_routes(s_ctx.server), TAG, "Failed to register WeChat routes");
    ESP_RETURN_ON_ERROR(http_server_register_webim_routes(s_ctx.server), TAG, "Failed to register Web IM routes");
    ESP_RETURN_ON_ERROR(http_server_register_webim_session_routes(s_ctx.server), TAG,
                        "Failed to register session routes");
    ESP_RETURN_ON_ERROR(httpd_register_err_handler(s_ctx.server, HTTPD_404_NOT_FOUND, http_server_captive_404_handler),
                        TAG, "Failed to register captive 404 handler");

    return ESP_OK;
}

esp_err_t http_server_stop(void)
{
    if (!s_ctx.server) {
        return ESP_OK;
    }

    http_server_llm_stop();
    http_server_webim_stop();
    esp_err_t err = httpd_stop(s_ctx.server);
    if (err == ESP_OK) {
        s_ctx.server = NULL;
        http_server_webim_stream_delete();
    }
    return err;
}
