/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <ctype.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

/*
 * Field catalogue
 *
 * Every NVS-backed config field is described here along with the group it
 * belongs to. The WebUI addresses fields by `name`; the C side stores them
 * in `app_config_t` at the given offset. Keeping the table in one place
 * lets both the GET (partial read) and POST (partial write) handlers share
 * the same serialisation logic.
 */

#define CONFIG_FIELD(group, field) { \
    #field, (group), \
    offsetof(app_config_t, field), \
    sizeof(((app_config_t *)0)->field) \
}

typedef struct {
    const char *name;
    const char *group;
    size_t offset;
    size_t size;
} config_field_def_t;

static const config_field_def_t CONFIG_FIELDS[] = {
    CONFIG_FIELD("wifi",         wifi_ssid),
    CONFIG_FIELD("wifi",         wifi_password),
    CONFIG_FIELD("wifi",         ap_ssid),
    CONFIG_FIELD("wifi",         ap_password),
    CONFIG_FIELD("wifi",         ap_behavior),

    CONFIG_FIELD("llm",          llm_api_key),
    CONFIG_FIELD("llm",          llm_backend_type),
    CONFIG_FIELD("llm",          llm_endpoint_provider),
    CONFIG_FIELD("llm",          llm_model),
    CONFIG_FIELD("llm",          llm_base_url),
    CONFIG_FIELD("llm",          llm_auth_type),
    CONFIG_FIELD("llm",          llm_timeout_ms),
    CONFIG_FIELD("llm",          llm_max_tokens),
    CONFIG_FIELD("llm",          llm_default_image_max_bytes),
    CONFIG_FIELD("llm",          llm_max_tokens_field),
    CONFIG_FIELD("llm",          llm_reasoning_effort),
    CONFIG_FIELD("llm",          llm_supports_tools),
    CONFIG_FIELD("llm",          llm_supports_vision),
    CONFIG_FIELD("llm",          llm_image_remote_url_only),

    CONFIG_FIELD("im",           qq_app_id),
    CONFIG_FIELD("im",           qq_app_secret),
    CONFIG_FIELD("im",           qq_msg_type),
    CONFIG_FIELD("im",           feishu_app_id),
    CONFIG_FIELD("im",           feishu_app_secret),
    CONFIG_FIELD("im",           tg_bot_token),
    CONFIG_FIELD("im",           wechat_token),
    CONFIG_FIELD("im",           wechat_base_url),
    CONFIG_FIELD("im",           wechat_cdn_base_url),
    CONFIG_FIELD("im",           wechat_account_id),

    CONFIG_FIELD("search",       search_brave_key),
    CONFIG_FIELD("search",       search_provider),
    CONFIG_FIELD("search",       search_bocha_key),
    CONFIG_FIELD("search",       search_tavily_key),
    CONFIG_FIELD("search",       search_http_allowlist),

    CONFIG_FIELD("im",           enabled_channels),
    CONFIG_FIELD("services",     runtime_format),
    CONFIG_FIELD("services",     scheduler_enabled),
    CONFIG_FIELD("services",     time_sync_enabled),
    CONFIG_FIELD("services",     mcp_server_enabled),

    CONFIG_FIELD("skills",       enabled_lua_modules),

    CONFIG_FIELD("time",         time_timezone),
};

static const size_t CONFIG_FIELD_COUNT = sizeof(CONFIG_FIELDS) / sizeof(CONFIG_FIELDS[0]);

static const char *TAG = "http_config_api";

/* ── Helpers ────────────────────────────────────────────────────────── */

static bool csv_contains(const char *csv, const char *token)
{
    if (!csv || !token) {
        return false;
    }
    size_t token_len = strlen(token);
    const char *cursor = csv;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == ',') {
            cursor++;
        }
        if (!*cursor) {
            break;
        }
        const char *comma = strchr(cursor, ',');
        size_t seg_len = comma ? (size_t)(comma - cursor) : strlen(cursor);
        while (seg_len > 0 && cursor[seg_len - 1] == ' ') {
            seg_len--;
        }
        if (seg_len == token_len && strncmp(cursor, token, token_len) == 0) {
            return true;
        }
        cursor += seg_len;
        if (comma) {
            cursor = comma + 1;
        }
    }
    return false;
}

static bool field_matches_filter(const config_field_def_t *field,
                                 const char *groups_csv,
                                 const char *fields_csv)
{
    if (!groups_csv && !fields_csv) {
        return true;
    }
    if (groups_csv && csv_contains(groups_csv, field->group)) {
        return true;
    }
    if (fields_csv && csv_contains(fields_csv, field->name)) {
        return true;
    }
    return false;
}

static const char *field_value(const app_config_t *config, const config_field_def_t *field)
{
    return ((const char *)config) + field->offset;
}

static char *field_mutable(app_config_t *config, const config_field_def_t *field)
{
    return ((char *)config) + field->offset;
}

static bool is_positive_decimal_string(const char *value)
{
    const unsigned char *cursor = (const unsigned char *)value;

    if (!cursor || !cursor[0]) {
        return false;
    }
    if (cursor[0] == '0') {
        return false;
    }

    while (*cursor) {
        if (!isdigit(*cursor)) {
            return false;
        }
        cursor++;
    }

    return true;
}

static bool is_boolean_string(const char *value)
{
    return value &&
           (strcmp(value, "true") == 0 ||
            strcmp(value, "false") == 0 ||
            strcmp(value, "1") == 0 ||
            strcmp(value, "0") == 0);
}

static bool is_reasoning_effort(const char *value)
{
    return value &&
           (strcmp(value, "none") == 0 ||
            strcmp(value, "low") == 0 ||
            strcmp(value, "medium") == 0 ||
            strcmp(value, "high") == 0 ||
            strcmp(value, "xhigh") == 0 ||
            strcmp(value, "max") == 0);
}

static bool is_sensitive_config_field(const char *name)
{
    static const char *SENSITIVE_FIELDS[] = {
        "wifi_password",
        "ap_password",
        "llm_api_key",
        "qq_app_secret",
        "feishu_app_secret",
        "tg_bot_token",
        "wechat_token",
        "search_brave_key",
        "search_tavily_key",
        "search_bocha_key",
        NULL,
    };

    for (const char **cursor = SENSITIVE_FIELDS; *cursor != NULL; cursor++) {
        if (strcmp(name, *cursor) == 0) {
            return true;
        }
    }
    return false;
}

/* Mask secrets for GET responses: reveal prefix/suffix, replace the middle
 * with equal-length asterisks. Empty strings are returned unchanged. */
static void mask_secret_value(const char *input, char *output, size_t output_size)
{
    if (!output || output_size == 0) {
        return;
    }
    if (!input) {
        output[0] = '\0';
        return;
    }

    size_t len = strlen(input);
    if (len == 0) {
        output[0] = '\0';
        return;
    }

    if (len <= 2) {
        strlcpy(output, input, output_size);
        return;
    }

    size_t prefix_len;
    size_t suffix_len;
    if (len > 20) {
        prefix_len = 6;
        suffix_len = 5;
    } else if (len > 10) {
        prefix_len = 2;
        suffix_len = 2;
    } else {
        prefix_len = 1;
        suffix_len = 1;
    }

    if (prefix_len + suffix_len >= len) {
        strlcpy(output, input, output_size);
        return;
    }

    size_t masked_len = len;
    if (masked_len + 1 > output_size) {
        strlcpy(output, input, output_size);
        return;
    }

    memcpy(output, input, prefix_len);
    memset(output + prefix_len, '*', len - prefix_len - suffix_len);
    memcpy(output + prefix_len + (len - prefix_len - suffix_len),
           input + len - suffix_len,
           suffix_len);
    output[masked_len] = '\0';
}

static esp_err_t validate_wifi_config_fields(const app_config_t *config, const char **message)
{
    return app_config_validate_wifi(config, message);
}

static esp_err_t emit_config(httpd_req_t *req,
                             const app_config_t *config,
                             const char *groups_csv,
                             const char *fields_csv,
                             cJSON *extra_meta)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        /* emit_config owns extra_meta once called; free it here since it is
         * never attached to root on this failure path (caller does not). */
        cJSON_Delete(extra_meta);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < CONFIG_FIELD_COUNT; i++) {
        const config_field_def_t *field = &CONFIG_FIELDS[i];
        if (!field_matches_filter(field, groups_csv, fields_csv)) {
            continue;
        }
        const char *raw = field_value(config, field);
        if (is_sensitive_config_field(field->name) && raw[0] != '\0') {
            char masked[APP_CONFIG_STR_LEN];
            mask_secret_value(raw, masked, sizeof(masked));
            http_server_json_add_string(root, field->name, masked);
        } else {
            http_server_json_add_string(root, field->name, raw);
        }
    }

    if (extra_meta) {
        cJSON_AddItemToObject(root, "_meta", extra_meta);
    }

    return http_server_send_json_response(req, root);
}

/* ── Handlers ───────────────────────────────────────────────────────── */

static esp_err_t config_get_handler(httpd_req_t *req)
{
    http_server_ctx_t *ctx = http_server_ctx();
    app_config_t *config = NULL;
    esp_err_t err;

    config = calloc(1, sizeof(*config));
    if (!config) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    err = ctx->services.load_config(config);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to load config");
    }

    char filter_buf[192];
    char *groups_csv = NULL;
    char *fields_csv = NULL;
    bool include_meta = false;

    if (http_server_query_get(req, "groups", filter_buf, sizeof(filter_buf)) == ESP_OK) {
        groups_csv = strdup(filter_buf);
    }
    if (http_server_query_get(req, "fields", filter_buf, sizeof(filter_buf)) == ESP_OK) {
        fields_csv = strdup(filter_buf);
    }
    if (http_server_query_get(req, "meta", filter_buf, sizeof(filter_buf)) == ESP_OK) {
        include_meta = (filter_buf[0] == '1' || strcmp(filter_buf, "true") == 0);
    }

    cJSON *meta = NULL;
    if (include_meta) {
        meta = cJSON_CreateObject();
        cJSON *groups = meta ? cJSON_CreateArray() : NULL;
        cJSON *fields = meta ? cJSON_CreateArray() : NULL;
        if (meta && groups && fields) {
            for (size_t i = 0; i < CONFIG_FIELD_COUNT; i++) {
                const config_field_def_t *field = &CONFIG_FIELDS[i];
                cJSON *entry = cJSON_CreateObject();
                if (entry) {
                    cJSON_AddStringToObject(entry, "name", field->name);
                    cJSON_AddStringToObject(entry, "group", field->group);
                    cJSON_AddItemToArray(fields, entry);
                }
            }

            for (size_t i = 0; i < CONFIG_FIELD_COUNT; i++) {
                const char *name = CONFIG_FIELDS[i].group;
                bool seen = false;
                cJSON *existing = NULL;
                cJSON_ArrayForEach(existing, groups) {
                    if (cJSON_IsString(existing) && strcmp(existing->valuestring, name) == 0) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    cJSON_AddItemToArray(groups, cJSON_CreateString(name));
                }
            }

            cJSON_AddItemToObject(meta, "groups", groups);
            cJSON_AddItemToObject(meta, "fields", fields);
        } else {
            cJSON_Delete(groups);
            cJSON_Delete(fields);
            cJSON_Delete(meta);
            meta = NULL;
        }
    }

    esp_err_t send_err = emit_config(req, config, groups_csv, fields_csv, meta);
    free(config);
    free(groups_csv);
    free(fields_csv);
    return send_err;
}

static esp_err_t config_post_handler(httpd_req_t *req)
{
    http_server_ctx_t *ctx = http_server_ctx();
    app_config_t *config = NULL;
    esp_err_t err;

    config = calloc(1, sizeof(*config));
    if (!config) {
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    err = ctx->services.load_config(config);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to load config");
    }

    cJSON *root = NULL;
    err = http_server_parse_json_body(req, &root);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
    }

    /* Partial writes: only fields present in the JSON body are applied.
     * Empty string is a valid value (lets the client clear a slot). */
    size_t applied_count = 0;
    bool wifi_changed = false;

    for (size_t i = 0; i < CONFIG_FIELD_COUNT; i++) {
        const config_field_def_t *field = &CONFIG_FIELDS[i];
        cJSON *item = cJSON_GetObjectItemCaseSensitive(root, field->name);
        if (item && strcmp(field->name, "search_provider") == 0 &&
                (!cJSON_IsString(item) || (strcmp(item->valuestring, "bocha") != 0 &&
                 strcmp(item->valuestring, "tavily") != 0 && strcmp(item->valuestring, "brave") != 0))) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "search_provider must be bocha/tavily/brave");
        }
        if (!cJSON_IsString(item)) {
            continue;
        }
        if (strcmp(field->name, "llm_endpoint_provider") == 0 && item->valuestring[0] &&
                strcmp(item->valuestring, "static") != 0) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Rust firmware supports only the static LLM endpoint provider");
        }
        if (strcmp(field->name, "llm_backend_type") == 0 && item->valuestring[0] &&
                strcmp(item->valuestring, "openai_compatible") != 0 &&
                strcmp(item->valuestring, "anthropic_compatible") != 0 &&
                strcmp(item->valuestring, "openai_responses") != 0) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unsupported Rust LLM backend");
        }
        if (strcmp(field->name, "llm_auth_type") == 0 && item->valuestring[0] &&
                strcmp(item->valuestring, "none") != 0 && strcmp(item->valuestring, "bearer") != 0 &&
                strcmp(item->valuestring, "api-key") != 0) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "LLM auth must be none, bearer or api-key");
        }
        if (strlen(item->valuestring) >= field->size) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Configuration setting is too long");
        }
        if (strcmp(field->name, "llm_max_tokens") == 0 ||
                strcmp(field->name, "llm_default_image_max_bytes") == 0) {
            if (!is_positive_decimal_string(item->valuestring)) {
                cJSON_Delete(root);
                free(config);
                return httpd_resp_send_err(req,
                                           HTTPD_400_BAD_REQUEST,
                                           strcmp(field->name, "llm_max_tokens") == 0 ?
                                               "llm_max_tokens must be a positive integer" :
                                               "llm_default_image_max_bytes must be a positive integer");
            }
        }
        if ((strcmp(field->name, "llm_supports_tools") == 0 ||
                strcmp(field->name, "llm_supports_vision") == 0 ||
                strcmp(field->name, "llm_image_remote_url_only") == 0) &&
                !is_boolean_string(item->valuestring)) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req,
                                       HTTPD_400_BAD_REQUEST,
                                       "LLM boolean fields must be true/false");
        }
        if (strcmp(field->name, "llm_reasoning_effort") == 0 &&
                !is_reasoning_effort(item->valuestring)) {
            cJSON_Delete(root);
            free(config);
            return httpd_resp_send_err(req,
                                       HTTPD_400_BAD_REQUEST,
                                       "llm_reasoning_effort must be none/low/medium/high/xhigh/max");
        }
        strlcpy(field_mutable(config, field), item->valuestring, field->size);
        wifi_changed = wifi_changed || strcmp(field->group, "wifi") == 0;
        applied_count++;
    }

    cJSON_Delete(root);

    if (applied_count == 0) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                   "Request did not contain any recognised fields");
    }

    const char *wifi_config_error = NULL;
    err = validate_wifi_config_fields(config, &wifi_config_error);
    if (err != ESP_OK) {
        free(config);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, wifi_config_error);
    }

    err = ctx->services.save_config(config);
    if (err == ESP_OK && wifi_changed) {
        ESP_LOGI(TAG, "Saved Web Wi-Fi config: sta_ssid=%s ap_ssid=%s ap_behavior=%s",
                 config->wifi_ssid,
                 config->ap_ssid[0] ? config->ap_ssid : "(auto:mac-suffix)",
                 config->ap_behavior);
    }
    free(config);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save config");
    }

    ESP_LOGI(TAG, "Saved %u config field%s", (unsigned)applied_count, applied_count == 1 ? "" : "s");

    cJSON *resp = cJSON_CreateObject();
    if (!resp) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddNumberToObject(resp, "applied", (double)applied_count);
    http_server_json_add_string(resp, "message",
                                "Saved. Restart the device to apply Wi-Fi, core LLM, service, and Lua module changes.");
    return http_server_send_json_response(req, resp);
}

// Available while runtime admission is paused for migration. Deliberately exports
// only selection metadata: normal GET config masks secrets and is not a backup.
static esp_err_t config_migration_get_handler(httpd_req_t *req)
{
    app_config_migration_t *config = calloc(1, sizeof(*config));
    if (!config)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    esp_err_t err = app_config_load_migration(config);
    cJSON *root = err == ESP_OK ? cJSON_CreateObject() : NULL;
    bool ok = root && cJSON_AddStringToObject(root, "runtime_format", config->runtime_format) &&
              cJSON_AddStringToObject(root, "enabled_lua_modules", config->enabled_lua_modules) &&
              cJSON_AddStringToObject(root, "enabled_cap_groups", config->enabled_cap_groups) &&
              cJSON_AddStringToObject(root, "llm_visible_cap_groups", config->llm_visible_cap_groups) &&
              cJSON_AddBoolToObject(root, "enabled_cap_groups_present", config->enabled_cap_groups_present) &&
              cJSON_AddBoolToObject(root, "llm_visible_cap_groups_present", config->llm_visible_cap_groups_present);
    free(config);
    if (!ok) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Cannot export legacy selection; preserve NVS backup");
    }
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=lua-migration-selection.json");
    return http_server_send_json_response(req, root);
}

esp_err_t http_server_register_config_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        {.uri = "/api/config/migration", .method = HTTP_GET, .handler = config_migration_get_handler},
        {.uri = "/api/config", .method = HTTP_GET, .handler = config_get_handler},
        {.uri = "/api/config", .method = HTTP_POST, .handler = config_post_handler},
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
