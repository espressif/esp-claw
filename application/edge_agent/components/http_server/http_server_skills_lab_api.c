/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include "claw_pkg.h"
#include "claw_service_ref.h"
#include "esp_log.h"

static const char *TAG = "http_skills_lab";

static esp_err_t send_error(httpd_req_t *req, esp_err_t err)
{
    const char *status = "500 Internal Server Error", *code = "failed";
    switch (err) {
    case ESP_ERR_NOT_SUPPORTED: status = "503 Service Unavailable"; code = "unavailable"; break;
    case ESP_ERR_INVALID_STATE: status = "409 Conflict"; code = "busy"; break;
    case ESP_ERR_NO_MEM: status = "503 Service Unavailable"; code = "no_memory"; break;
    default: break;
    }
    ESP_LOGW(TAG, "%s: %s", req->uri, esp_err_to_name(err));
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddStringToObject(body, "error", code);
    httpd_resp_set_status(req, status);
    return http_server_send_json_response(req, body);
}

// The access token and the pending sign-in code never leave the device through this API.
static esp_err_t account_handler(httpd_req_t *req)
{
    claw_service_ref_handle_t ref = http_server_runtime()->pkg;
    claw_pkg_handle_t pkg = ref ? claw_service_ref_acquire(ref) : NULL;
    claw_pkg_account_t account = {0};
    esp_err_t err = pkg ? claw_pkg_account(pkg, &account) : ESP_OK;
    if (pkg) {
        claw_service_ref_release(ref);
    }
    if (err != ESP_OK) {
        return send_error(req, err);
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(root, "available", pkg != NULL);
    cJSON_AddBoolToObject(root, "signed_in", account.signed_in);
    cJSON_AddBoolToObject(root, "pending", account.user_code[0] != '\0');
    http_server_json_add_string(root, "account", account.account);
    return http_server_send_json_response(req, root);
}

// Forgets the credential on the device and revokes it on the store in the package worker.
static esp_err_t logout_handler(httpd_req_t *req)
{
    claw_service_ref_handle_t ref = http_server_runtime()->pkg;
    claw_pkg_handle_t pkg = ref ? claw_service_ref_acquire(ref) : NULL;
    uint32_t job = 0;
    esp_err_t err = pkg ? claw_pkg_logout(pkg, &job) : ESP_ERR_NOT_SUPPORTED;
    if (pkg) {
        claw_service_ref_release(ref);
    }
    if (err != ESP_OK) {
        return send_error(req, err);
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "job", job);
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_skills_lab_routes(httpd_handle_t server)
{
    static const httpd_uri_t handlers[] = {
        {.uri = "/api/skills_lab/account", .method = HTTP_GET, .handler = account_handler},
        {.uri = "/api/skills_lab/logout", .method = HTTP_POST, .handler = logout_handler},
    };
    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = http_server_register_runtime_route(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
