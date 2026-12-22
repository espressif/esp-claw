/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_json.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "llm_settings.h"

#define MODEL_QUERY_TIMEOUT_MS 20000
#define MODEL_QUERY_STACK_BYTES 6144
#define MODEL_QUERY_PRIORITY 4
#define MODEL_RESPONSE_MAX_BYTES (128U * 1024U)
#define MODEL_RESPONSE_CHUNK_BYTES 4096U
#define MODEL_QUERY_MAX_MODELS 256
#define MODEL_QUERY_MAX_PAGES 16
#define MODEL_QUERY_PAGE_SIZE 20
#define MODEL_QUERY_CURSOR_BYTES 256
#define MODEL_QUERY_STOP_POLL_MS 20
#define MODEL_SECRET_PLACEHOLDER "********"
#define MODEL_ANTHROPIC_VERSION "2023-06-01"
#define MODEL_GEMINI_PREFIX "models/"
#define MODEL_DASHSCOPE_NATIVE_SUFFIX "/api/v1"
#define MODEL_DASHSCOPE_COMPAT_SUFFIX "/compatible-mode/v1"

typedef struct {
    http_server_ctx_t *owner;
    httpd_req_t *req;
    llm_settings_t config;
    int64_t deadline_us;
    const char *error;
    bool truncated;
    char cursor[MODEL_QUERY_CURSOR_BYTES];
    char encoded[MODEL_QUERY_CURSOR_BYTES * 3];
    char url[sizeof(((llm_settings_t *)0)->llm_base_url) + sizeof(MODEL_DASHSCOPE_COMPAT_SUFFIX) + MODEL_QUERY_CURSOR_BYTES * 3 + 64];
} model_query_t;

static esp_err_t query_error(httpd_req_t *req, const char *status, const char *code)
{
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddStringToObject(root, "error", code)) {
        cJSON_Delete(root);
        root = NULL;
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
    }
    httpd_resp_set_status(req, status);
    return http_server_send_json_response(req, root);
}

static bool copy_field(const cJSON *root, const char *key, char *out, size_t capacity)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!cJSON_IsString(item) || !item->valuestring || strlen(item->valuestring) >= capacity) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)item->valuestring; *p; p++) {
        if (*p < ' ' || *p == 127) {
            return false;
        }
    }
    strlcpy(out, item->valuestring, capacity);
    return true;
}

static bool valid_base_url(char *url)
{
    size_t prefix = !strncmp(url, "https://", 8) ? 8 : !strncmp(url, "http://", 7) ? 7 : 0;
    if (!prefix || !url[prefix] || url[prefix] == '/' || strpbrk(url, "?#@\\ \t\r\n")) {
        return false;
    }
    size_t length = strlen(url);
    while (length > prefix && url[length - 1] == '/') {
        url[--length] = '\0';
    }
    return true;
}

static bool is_image_gen_backend(const char *backend)
{
    return !strcmp(backend, "openai_images") || !strcmp(backend, "gemini") || !strcmp(backend, "dashscope");
}

static bool is_gemini_backend(const char *backend)
{
    return !strcmp(backend, "gemini");
}

static bool is_dashscope_backend(const char *backend)
{
    return !strcmp(backend, "dashscope");
}

static const char *effective_image_gen_auth(const char *backend, const char *auth)
{
    if (auth && auth[0]) {
        return auth;
    }
    return is_gemini_backend(backend) ? "api-key" : "bearer";
}

typedef struct {
    char base_url[sizeof(((llm_settings_t *)0)->llm_base_url)];
    char backend_type[sizeof(((llm_settings_t *)0)->llm_backend_type)];
    char auth_type[sizeof(((llm_settings_t *)0)->llm_auth_type)];
    char api_key[sizeof(((llm_settings_t *)0)->llm_api_key)];
} saved_endpoint_t;

static esp_err_t resolve_stored_api_key(model_query_t *job, bool image_gen)
{
    const char *component = image_gen ? "image_gen" : "llm";
    const char *base_url_field = image_gen ? "image_gen_base_url" : "llm_base_url";
    const char *backend_field = image_gen ? "image_gen_backend_type" : "llm_backend_type";
    const char *auth_field = image_gen ? "image_gen_auth_type" : "llm_auth_type";
    const char *key_field = image_gen ? "image_gen_api_key" : "llm_api_key";

    saved_endpoint_t *saved = calloc(1, sizeof(*saved));
    if (!saved) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = app_config_read_field(job->owner->settings, component, base_url_field,
                                          saved->base_url, sizeof(saved->base_url));
    if (err == ESP_OK) {
        err = app_config_read_field(job->owner->settings, component, backend_field,
                                    saved->backend_type, sizeof(saved->backend_type));
    }
    if (err == ESP_OK) {
        err = app_config_read_field(job->owner->settings, component, auth_field,
                                    saved->auth_type, sizeof(saved->auth_type));
    }
    if (err == ESP_OK) {
        err = app_config_read_field(job->owner->settings, component, key_field,
                                    saved->api_key, sizeof(saved->api_key));
    }
    // Never forward a stored credential to an edited endpoint or authentication scheme.
    if (err == ESP_OK) {
        const char *saved_auth = image_gen ? effective_image_gen_auth(saved->backend_type, saved->auth_type)
                                 : saved->auth_type;
        if (!strcmp(saved->base_url, job->config.llm_base_url) &&
                !strcmp(saved_auth, job->config.llm_auth_type) &&
                !strcmp(saved->backend_type, job->config.llm_backend_type)) {
            strlcpy(job->config.llm_api_key, saved->api_key, sizeof(job->config.llm_api_key));
        } else {
            job->config.llm_api_key[0] = '\0';
        }
    }
    memset(saved, 0, sizeof(*saved));
    free(saved);
    saved = NULL;
    return err;
}

static esp_err_t read_query(model_query_t *job, const cJSON *root)
{
    llm_settings_t *config = &job->config;
    if (!cJSON_IsObject(root) ||
            !copy_field(root, "base_url", config->llm_base_url, sizeof(config->llm_base_url)) ||
            !copy_field(root, "backend_type", config->llm_backend_type, sizeof(config->llm_backend_type)) ||
            !copy_field(root, "auth_type", config->llm_auth_type, sizeof(config->llm_auth_type)) ||
            !copy_field(root, "api_key", config->llm_api_key, sizeof(config->llm_api_key))) {
        return ESP_ERR_INVALID_ARG;
    }
    bool image_gen = is_image_gen_backend(config->llm_backend_type);
    bool anthropic = !strcmp(config->llm_backend_type, "anthropic_compatible");
    if (image_gen && !config->llm_auth_type[0]) {
        strlcpy(config->llm_auth_type, effective_image_gen_auth(config->llm_backend_type, ""),
                sizeof(config->llm_auth_type));
    }
    if ((!image_gen && !anthropic && strcmp(config->llm_backend_type, "openai_compatible") &&
            strcmp(config->llm_backend_type, "openai_responses")) ||
            (strcmp(config->llm_auth_type, "bearer") && strcmp(config->llm_auth_type, "api-key") && strcmp(config->llm_auth_type, "none"))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!strcmp(config->llm_auth_type, "none")) {
        config->llm_api_key[0] = '\0';
    } else if (!strcmp(config->llm_api_key, MODEL_SECRET_PLACEHOLDER)) {
        esp_err_t err = resolve_stored_api_key(job, image_gen);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (strcmp(config->llm_auth_type, "none") && !config->llm_api_key[0]) {
        job->error = "credentials_required";
        return ESP_ERR_INVALID_ARG;
    }
    return valid_base_url(config->llm_base_url) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static int remaining_ms(const model_query_t *job)
{
    int64_t remaining = job->deadline_us - esp_timer_get_time();
    if (remaining <= 0 || atomic_load(&job->owner->llm_models_stopping)) {
        return 0;
    }
    return (int)((remaining + 999) / 1000);
}

static esp_err_t read_page(model_query_t *job, const char *url, cJSON **out)
{
    *out = NULL;
    int timeout = remaining_ms(job);
    if (!timeout) {
        return ESP_ERR_TIMEOUT;
    }
    esp_http_client_config_t options = {
        .url = url,
        .timeout_ms = timeout,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&options);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    char authorization[sizeof(job->config.llm_api_key) + sizeof("Bearer ")];
    bool api_key = !strcmp(job->config.llm_auth_type, "api-key");
    const char *auth_header = !api_key ? "Authorization" :
                              is_gemini_backend(job->config.llm_backend_type) ? "x-goog-api-key" : "x-api-key";
    snprintf(authorization, sizeof(authorization), "%s%s", api_key ? "" : "Bearer ", job->config.llm_api_key);
    esp_err_t err = ESP_OK;
    if (strcmp(job->config.llm_auth_type, "none")) {
        err = esp_http_client_set_header(client, auth_header, authorization);
    }
    if (err == ESP_OK && !strcmp(job->config.llm_backend_type, "anthropic_compatible")) {
        err = esp_http_client_set_header(client, "anthropic-version", MODEL_ANTHROPIC_VERSION);
    }
    if (err == ESP_OK) {
        err = esp_http_client_open(client, 0);
    }
    if (err == ESP_OK) {
        timeout = remaining_ms(job);
        err = timeout ? esp_http_client_set_timeout_ms(client, timeout) : ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK && esp_http_client_fetch_headers(client) < 0) {
        err = ESP_FAIL;
    }
    int status = esp_http_client_get_status_code(client);
    if (err == ESP_OK && status != 200) {
        // Return only fixed error codes; upstream bodies can contain credentials.
        job->error = status == 401 || status == 403 ? "auth_failed" :
                     status == 404 || status == 405 || status == 501 ? "unsupported" :
                     status == 429 ? "rate_limited" : "upstream_error";
        err = ESP_FAIL;
    }
    char *body = NULL;
    size_t used = 0, capacity = 0;
    while (err == ESP_OK) {
        timeout = remaining_ms(job);
        if (!timeout) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        err = esp_http_client_set_timeout_ms(client, timeout);
        if (err != ESP_OK) {
            break;
        }
        if (capacity - used < MODEL_RESPONSE_CHUNK_BYTES + 1) {
            size_t next = capacity + MODEL_RESPONSE_CHUNK_BYTES + 1;
            if (next > MODEL_RESPONSE_MAX_BYTES + 1) {
                next = MODEL_RESPONSE_MAX_BYTES + 1;
            }
            char *grown = realloc(body, next);
            if (!grown) {
                err = ESP_ERR_NO_MEM;
                break;
            }
            body = grown;
            capacity = next;
        }
        int received = esp_http_client_read(client, body + used, (int)(capacity - used - 1));
        if (received < 0) {
            err = ESP_FAIL;
            break;
        }
        used += (size_t)received;
        if (esp_http_client_is_complete_data_received(client)) {
            body[used] = '\0';
            *out = claw_json_parse_bounded(body, used, MODEL_RESPONSE_MAX_BYTES);
            if (!*out) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
            break;
        }
        if (used == MODEL_RESPONSE_MAX_BYTES) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        if (!received) {
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
    }
    free(body);
    body = NULL;
    esp_http_client_cleanup(client);
    client = NULL;
    memset(authorization, 0, sizeof(authorization));
    return err;
}

static bool contains_model(const cJSON *models, const char *id)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, models) {
        if (!strcmp(item->valuestring, id)) {
            return true;
        }
    }
    return false;
}

static esp_err_t add_model_id(model_query_t *job, cJSON *models, const char *id)
{
    // Model identifiers must fit the existing persisted field without modification.
    if (strlen(id) >= sizeof(job->config.llm_model) || cJSON_GetArraySize(models) >= MODEL_QUERY_MAX_MODELS) {
        job->truncated = true;
        return ESP_OK;
    }
    if (!contains_model(models, id)) {
        cJSON *value = cJSON_CreateString(id);
        if (!value || !cJSON_AddItemToArray(models, value)) {
            cJSON_Delete(value);
            value = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

static esp_err_t append_models(model_query_t *job, const cJSON *page, cJSON *models)
{
    if (is_gemini_backend(job->config.llm_backend_type)) {
        const cJSON *items = cJSON_GetObjectItemCaseSensitive(page, "models");
        if (!items) {
            return cJSON_IsObject(page) && !page->child ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
        }
        if (!cJSON_IsArray(items)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        const cJSON *item;
        cJSON_ArrayForEach(item, items) {
            const cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
            if (!cJSON_IsString(name) || !name->valuestring || !name->valuestring[0]) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            const char *id = name->valuestring;
            size_t prefix_len = sizeof(MODEL_GEMINI_PREFIX) - 1;
            if (!strncmp(id, MODEL_GEMINI_PREFIX, prefix_len)) {
                id += prefix_len;
            }
            if (!id[0]) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            esp_err_t err = add_model_id(job, models, id);
            if (err != ESP_OK) {
                return err;
            }
        }
        return ESP_OK;
    }
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(page, "data");
    if (!cJSON_IsArray(data)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, data) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        if (!cJSON_IsString(id) || !id->valuestring || !id->valuestring[0]) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        esp_err_t err = add_model_id(job, models, id->valuestring);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static void build_models_url(model_query_t *job, bool anthropic, bool gemini)
{
    size_t length = 0;
    for (const unsigned char *p = (const unsigned char *)job->cursor; *p; p++) {
        snprintf(job->encoded + length, sizeof(job->encoded) - length, "%%%02X", *p);
        length += 3;
    }
    job->encoded[length] = '\0';
    if (anthropic) {
        snprintf(job->url, sizeof(job->url), "%s/models?limit=%d%s%s", job->config.llm_base_url, MODEL_QUERY_PAGE_SIZE,
                 job->cursor[0] ? "&after_id=" : "", job->encoded);
    } else if (gemini) {
        snprintf(job->url, sizeof(job->url), "%s/models?pageSize=%d%s%s", job->config.llm_base_url, MODEL_QUERY_PAGE_SIZE,
                 job->cursor[0] ? "&pageToken=" : "", job->encoded);
    } else if (is_dashscope_backend(job->config.llm_backend_type)) {
        // DashScope serves its model catalog on the OpenAI-compatible path rather than /api/v1.
        size_t base_len = strlen(job->config.llm_base_url);
        size_t suffix_len = sizeof(MODEL_DASHSCOPE_NATIVE_SUFFIX) - 1;
        if (base_len > suffix_len &&
                !strcmp(job->config.llm_base_url + base_len - suffix_len, MODEL_DASHSCOPE_NATIVE_SUFFIX)) {
            snprintf(job->url, sizeof(job->url), "%.*s%s/models",
                     (int)(base_len - suffix_len), job->config.llm_base_url, MODEL_DASHSCOPE_COMPAT_SUFFIX);
        } else {
            snprintf(job->url, sizeof(job->url), "%s/models", job->config.llm_base_url);
        }
    } else {
        snprintf(job->url, sizeof(job->url), "%s/models", job->config.llm_base_url);
    }
}

static esp_err_t query_models(model_query_t *job, cJSON *models)
{
    job->cursor[0] = '\0';
    bool anthropic = !strcmp(job->config.llm_backend_type, "anthropic_compatible");
    bool gemini = is_gemini_backend(job->config.llm_backend_type);
    for (unsigned page_index = 0; page_index < MODEL_QUERY_MAX_PAGES; page_index++) {
        build_models_url(job, anthropic, gemini);
        cJSON *page = NULL;
        esp_err_t err = read_page(job, job->url, &page);
        if (err == ESP_OK) {
            err = append_models(job, page, models);
        }
        bool more = false;
        if (err == ESP_OK && anthropic && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(page, "has_more"))) {
            more = true;
            char next[sizeof(job->cursor)];
            if (!copy_field(page, "last_id", next, sizeof(next)) || !next[0] || !strcmp(next, job->cursor)) {
                err = ESP_ERR_INVALID_RESPONSE;
            } else {
                strlcpy(job->cursor, next, sizeof(job->cursor));
            }
        } else if (err == ESP_OK && gemini) {
            const cJSON *token = cJSON_GetObjectItemCaseSensitive(page, "nextPageToken");
            if (token && (!cJSON_IsString(token) || !token->valuestring)) {
                err = ESP_ERR_INVALID_RESPONSE;
            } else if (token && token->valuestring[0]) {
                more = true;
                char next[sizeof(job->cursor)];
                if (!copy_field(page, "nextPageToken", next, sizeof(next)) || !strcmp(next, job->cursor)) {
                    err = ESP_ERR_INVALID_RESPONSE;
                } else {
                    strlcpy(job->cursor, next, sizeof(job->cursor));
                }
            }
        }
        cJSON_Delete(page);
        page = NULL;
        if (err != ESP_OK || !more) {
            return err;
        }
        if (cJSON_GetArraySize(models) >= MODEL_QUERY_MAX_MODELS || page_index + 1 == MODEL_QUERY_MAX_PAGES) {
            job->truncated = true;
            return ESP_OK;
        }
    }
    return ESP_OK;
}

static void model_worker(void *arg)
{
    model_query_t *job = arg;
    http_server_ctx_t *owner = job->owner;
    cJSON *root = cJSON_CreateObject();
    cJSON *models = root ? cJSON_AddArrayToObject(root, "models") : NULL;
    esp_err_t err = models ? query_models(job, models) : ESP_ERR_NO_MEM;
    if (err == ESP_OK && !cJSON_AddBoolToObject(root, "truncated", job->truncated)) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        (void)http_server_send_json_response(job->req, root);
        root = NULL;
    } else {
        cJSON_Delete(root);
        root = NULL;
        if (!job->error) {
            job->error = err == ESP_ERR_NO_MEM ? "no_memory" : err == ESP_ERR_TIMEOUT || !remaining_ms(job) ? "timeout" :
                         err == ESP_ERR_INVALID_SIZE ? "response_too_large" : err == ESP_ERR_INVALID_RESPONSE ? "invalid_response" : "network_error";
        }
        ESP_LOGW("http_llm", "Model discovery failed: %s", job->error);
        (void)query_error(job->req, err == ESP_ERR_TIMEOUT ? "504 Gateway Timeout" : "502 Bad Gateway", job->error);
    }
    (void)httpd_req_async_handler_complete(job->req);
    job->req = NULL;
    memset(&job->config, 0, sizeof(job->config));
    free(job);
    job = NULL;
    atomic_store(&owner->llm_models_busy, false);
    vTaskDelete(NULL);
}

static esp_err_t models_handler(httpd_req_t *req)
{
    http_server_ctx_t *owner = http_server_ctx();
    bool expected = false;
    if (atomic_load(&owner->llm_models_stopping) || !atomic_compare_exchange_strong(&owner->llm_models_busy, &expected, true)) {
        return query_error(req, "503 Service Unavailable", "busy");
    }
    model_query_t *job = calloc(1, sizeof(*job));
    cJSON *root = NULL;
    esp_err_t err = job ? http_server_parse_json_body(req, &root) : ESP_ERR_NO_MEM;
    if (job) {
        job->owner = owner;
    }
    if (err == ESP_OK) {
        err = read_query(job, root);
    }
    cJSON_Delete(root);
    root = NULL;
    if (err == ESP_OK && atomic_load(&owner->llm_models_stopping)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        err = httpd_req_async_handler_begin(req, &job->req);
    }
    if (err == ESP_OK) {
        job->deadline_us = esp_timer_get_time() + (int64_t)MODEL_QUERY_TIMEOUT_MS * 1000;
        if (xTaskCreate(model_worker, "llm_models", MODEL_QUERY_STACK_BYTES, job, MODEL_QUERY_PRIORITY, NULL) == pdPASS) {
            return ESP_OK;
        }
        err = ESP_ERR_NO_MEM;
    }
    httpd_req_t *response = job && job->req ? job->req : req;
    esp_err_t sent = query_error(response, err == ESP_ERR_NO_MEM ? "503 Service Unavailable" : "400 Bad Request",
                                 job && job->error ? job->error : err == ESP_ERR_NO_MEM ? "no_memory" : "invalid_request");
    if (job) {
        if (job->req) {
            (void)httpd_req_async_handler_complete(job->req);
            job->req = NULL;
        }
        memset(&job->config, 0, sizeof(job->config));
        free(job);
        job = NULL;
    }
    atomic_store(&owner->llm_models_busy, false);
    return sent;
}

void http_server_llm_stop(void)
{
    http_server_ctx_t *owner = http_server_ctx();
    atomic_store(&owner->llm_models_stopping, true);
    // HTTPD and the settings owner must outlive the outstanding async request.
    while (atomic_load(&owner->llm_models_busy)) {
        vTaskDelay(pdMS_TO_TICKS(MODEL_QUERY_STOP_POLL_MS));
    }
}

esp_err_t http_server_register_llm_routes(httpd_handle_t server)
{
    const httpd_uri_t route = {.uri = "/api/llm/models", .method = HTTP_POST, .handler = models_handler};
    return httpd_register_uri_handler(server, &route);
}
