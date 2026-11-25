/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
static esp_err_t config_error(httpd_req_t *req, esp_err_t err, const char *message)
{
    httpd_resp_set_status(req, err == ESP_ERR_INVALID_STATE ? "409 Conflict" :
                          err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE ? "400 Bad Request" :
                          err == ESP_ERR_NOT_FOUND ? "404 Not Found" : "500 Internal Server Error");
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddStringToObject(root, "error", message ? message : esp_err_to_name(err))) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }
    return http_server_send_json_response(req, root);
}

static esp_err_t config_get_handler(httpd_req_t *req)
{
    char groups[96], fields[128];
    const char *group_filter = NULL, *field_filter = NULL;
    esp_err_t err = http_server_query_get(req, "groups", groups, sizeof(groups));
    if (err == ESP_OK) {
        group_filter = groups;
    } else if (err != ESP_ERR_NOT_FOUND) {
        return config_error(req, ESP_ERR_INVALID_ARG, "Invalid group filter");
    }
    err = http_server_query_get(req, "fields", fields, sizeof(fields));
    if (err == ESP_OK) {
        field_filter = fields;
    } else if (err != ESP_ERR_NOT_FOUND) {
        return config_error(req, ESP_ERR_INVALID_ARG, "Invalid field filter");
    }
    cJSON *root = NULL;
    err = app_config_get_json(http_server_ctx()->settings, group_filter, field_filter, &root);
    return err == ESP_OK ? http_server_send_json_response(req, root) : config_error(req, err, "Could not read component configuration");
}

static esp_err_t config_post_handler(httpd_req_t *req)
{
    cJSON *patch = NULL;
    esp_err_t err = http_server_parse_json_body(req, &patch);
    if (err != ESP_OK) {
        return config_error(req, err, "Invalid JSON configuration");
    }
    uint32_t operation;
    const char *message = NULL;
    err = app_config_submit(http_server_ctx()->settings, patch, &operation, &message);
    if (err != ESP_OK) {
        esp_err_t sent = config_error(req, err, message ? message : "Configuration was not accepted");
        cJSON_Delete(patch);
        return sent;
    }
    cJSON *root = NULL;
    err = app_config_operation_json(http_server_ctx()->settings, operation, &root);
    if (err != ESP_OK) {
        return config_error(req, err, "Could not read accepted operation");
    }
    httpd_resp_set_status(req, "202 Accepted");
    return http_server_send_json_response(req, root);
}

static esp_err_t config_operation_handler(httpd_req_t *req)
{
    char id[16];
    uint32_t operation = 0;
    esp_err_t query = http_server_query_get(req, "operation_id", id, sizeof(id));
    if (query == ESP_OK) {
        char *end;
        errno = 0;
        unsigned long parsed = strtoul(id, &end, 10);
        if (id[0] < '0' || id[0] > '9' || *end || errno || !parsed || parsed > UINT32_MAX) {
            return config_error(req, ESP_ERR_INVALID_ARG, "Invalid operation ID");
        }
        operation = (uint32_t)parsed;
    } else if (query != ESP_ERR_NOT_FOUND) {
        return config_error(req, ESP_ERR_INVALID_ARG, "Invalid operation ID");
    }
    cJSON *root = NULL;
    esp_err_t err = app_config_operation_json(http_server_ctx()->settings, operation, &root);
    return err == ESP_OK ? http_server_send_json_response(req, root) : config_error(req, err, NULL);
}

static esp_err_t config_migration_get_handler(httpd_req_t *req)
{
    app_config_migration_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return config_error(req, ESP_ERR_NO_MEM, NULL);
    }
    esp_err_t err = app_config_load_migration(http_server_ctx()->settings, config);
    cJSON *root = err == ESP_OK ? cJSON_CreateObject() : NULL;
    if (root) {
#define ADD(name) if (!cJSON_AddStringToObject(root, #name, config->name)) err = ESP_ERR_NO_MEM
        ADD(runtime_format); ADD(enabled_cap_groups); ADD(llm_visible_cap_groups);
#undef ADD
        if (!cJSON_AddBoolToObject(root, "enabled_cap_groups_present", config->enabled_cap_groups_present) ||
                !cJSON_AddBoolToObject(root, "llm_visible_cap_groups_present", config->llm_visible_cap_groups_present)) {
            err = ESP_ERR_NO_MEM;
        }
    } else if (err == ESP_OK) {
        err = ESP_ERR_NO_MEM;
    }
    free(config);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        return config_error(req, err, "Cannot export migration selection; preserve NVS backup");
    }
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=lua-migration-selection.json");
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_config_routes(httpd_handle_t server)
{
    const httpd_uri_t routes[] = {
        {.uri = "/api/config/migration", .method = HTTP_GET, .handler = config_migration_get_handler},
        {.uri = "/api/config/operations", .method = HTTP_GET, .handler = config_operation_handler},
        {.uri = "/api/config", .method = HTTP_GET, .handler = config_get_handler},
        {.uri = "/api/config", .method = HTTP_POST, .handler = config_post_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
