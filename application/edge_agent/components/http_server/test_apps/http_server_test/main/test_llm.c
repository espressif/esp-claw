/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "../../../http_server_llm_api.c"

#include "unity.h"

struct esp_http_client {
    const char *body;
    size_t offset;
};

static struct esp_http_client s_client;
static llm_settings_t s_saved;
static saved_endpoint_t s_saved_image_gen;
static http_server_ctx_t s_owner;
static const char *s_pages[2];
static int s_page;
static int s_status;
static unsigned s_active;
static char s_url[768];
static char s_auth_name[32];
static char s_auth_value[384];
static char s_version[32];

esp_err_t app_config_read_field(app_config_handle_t handle, const char *component, const char *field,
                                char *out, size_t capacity)
{
    (void)handle;
    const char *value = NULL;
    if (!strcmp(component, "llm")) {
        if (!strcmp(field, "llm_base_url")) {
            value = s_saved.llm_base_url;
        } else if (!strcmp(field, "llm_backend_type")) {
            value = s_saved.llm_backend_type;
        } else if (!strcmp(field, "llm_auth_type")) {
            value = s_saved.llm_auth_type;
        } else if (!strcmp(field, "llm_api_key")) {
            value = s_saved.llm_api_key;
        }
    } else if (!strcmp(component, "image_gen")) {
        if (!strcmp(field, "image_gen_base_url")) {
            value = s_saved_image_gen.base_url;
        } else if (!strcmp(field, "image_gen_backend_type")) {
            value = s_saved_image_gen.backend_type;
        } else if (!strcmp(field, "image_gen_auth_type")) {
            value = s_saved_image_gen.auth_type;
        } else if (!strcmp(field, "image_gen_api_key")) {
            value = s_saved_image_gen.api_key;
        }
    }
    if (!value) {
        return ESP_ERR_NOT_FOUND;
    }
    if (strlen(value) >= capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(out, value, capacity);
    return ESP_OK;
}

esp_http_client_handle_t __wrap_esp_http_client_init(const esp_http_client_config_t *config)
{
    TEST_ASSERT_TRUE(config->disable_auto_redirect);
    TEST_ASSERT_GREATER_THAN(0, config->timeout_ms);
    TEST_ASSERT_NOT_NULL(config->crt_bundle_attach);
    TEST_ASSERT_LESS_THAN(2, s_page);
    strlcpy(s_url, config->url, sizeof(s_url));
    s_client = (struct esp_http_client) {
        .body = s_pages[s_page++]
    };
    s_active++;
    return &s_client;
}

esp_err_t __wrap_esp_http_client_set_header(esp_http_client_handle_t client, const char *name, const char *value)
{
    (void)client;
    if (!strcmp(name, "anthropic-version")) {
        strlcpy(s_version, value, sizeof(s_version));
    } else {
        strlcpy(s_auth_name, name, sizeof(s_auth_name));
        strlcpy(s_auth_value, value, sizeof(s_auth_value));
    }
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout)
{
    (void)client;
    TEST_ASSERT_GREATER_THAN(0, timeout);
    return ESP_OK;
}

esp_err_t __wrap_esp_http_client_open(esp_http_client_handle_t client, int size)
{
    (void)client;
    TEST_ASSERT_EQUAL(0, size);
    return ESP_OK;
}

int64_t __wrap_esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    (void)client;
    return 0;
}

int __wrap_esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    (void)client;
    return s_status;
}

int __wrap_esp_http_client_read(esp_http_client_handle_t client, char *buffer, int capacity)
{
    size_t take = strlen(client->body) - client->offset;
    if (take > 17) {
        take = 17;
    }
    if (take > (size_t)capacity) {
        take = capacity;
    }
    memcpy(buffer, client->body + client->offset, take);
    client->offset += take;
    return (int)take;
}

bool __wrap_esp_http_client_is_complete_data_received(esp_http_client_handle_t client)
{
    return client->offset == strlen(client->body);
}

esp_err_t __wrap_esp_http_client_cleanup(esp_http_client_handle_t client)
{
    (void)client;
    s_active--;
    return ESP_OK;
}

static void reset_query(model_query_t *job, const char *backend, const char *auth)
{
    memset(&s_owner, 0, sizeof(s_owner));
    memset(&s_saved, 0, sizeof(s_saved));
    memset(&s_saved_image_gen, 0, sizeof(s_saved_image_gen));
    *job = (model_query_t) {
        .owner = &s_owner,
        .deadline_us = esp_timer_get_time() + MODEL_QUERY_TIMEOUT_MS * 1000LL,
    };
    strlcpy(job->config.llm_base_url, "https://models.invalid/v1", sizeof(job->config.llm_base_url));
    strlcpy(job->config.llm_backend_type, backend, sizeof(job->config.llm_backend_type));
    strlcpy(job->config.llm_auth_type, auth, sizeof(job->config.llm_auth_type));
    strlcpy(job->config.llm_api_key, "test-key", sizeof(job->config.llm_api_key));
    s_status = 200;
    s_page = 0;
    s_active = 0;
    s_auth_name[0] = s_auth_value[0] = s_version[0] = '\0';
    s_pages[0] = "{\"data\":[{\"id\":\"model-b\"},{\"id\":\"model-a\"},{\"id\":\"model-a\"}]}";
    s_pages[1] = "{\"data\":[{\"id\":\"model-c\"}]}";
}

TEST_CASE("model discovery follows protocols, deduplicates IDs and paginates Anthropic", "[http_server]")
{
    model_query_t job;
    reset_query(&job, "openai_responses", "bearer");
    cJSON *models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_OK, query_models(&job, models));
    TEST_ASSERT_EQUAL_STRING("https://models.invalid/v1/models", s_url);
    TEST_ASSERT_EQUAL_STRING("Authorization", s_auth_name);
    TEST_ASSERT_EQUAL_STRING("Bearer test-key", s_auth_value);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(models));
    TEST_ASSERT_EQUAL(0, s_active);
    cJSON_Delete(models);

    reset_query(&job, "anthropic_compatible", "api-key");
    s_pages[0] = "{\"data\":[{\"id\":\"model-a\"}],\"has_more\":true,\"last_id\":\"model/a\"}";
    models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_OK, query_models(&job, models));
    TEST_ASSERT_EQUAL(2, s_page);
    TEST_ASSERT_NOT_NULL(strstr(s_url, "after_id=%6D%6F%64%65%6C%2F%61"));
    TEST_ASSERT_EQUAL_STRING("x-api-key", s_auth_name);
    TEST_ASSERT_EQUAL_STRING("test-key", s_auth_value);
    TEST_ASSERT_EQUAL_STRING(MODEL_ANTHROPIC_VERSION, s_version);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(models));
    TEST_ASSERT_EQUAL(0, s_active);
    cJSON_Delete(models);
}

TEST_CASE("model discovery rejects edited endpoints for stored keys and validates query inputs", "[http_server]")
{
    model_query_t job;
    reset_query(&job, "openai_compatible", "bearer");
    s_saved = job.config;
    cJSON *input = cJSON_CreateObject();
    cJSON_AddStringToObject(input, "base_url", s_saved.llm_base_url);
    cJSON_AddStringToObject(input, "backend_type", s_saved.llm_backend_type);
    cJSON_AddStringToObject(input, "auth_type", s_saved.llm_auth_type);
    cJSON_AddStringToObject(input, "api_key", MODEL_SECRET_PLACEHOLDER);
    TEST_ASSERT_EQUAL(ESP_OK, read_query(&job, input));
    TEST_ASSERT_EQUAL_STRING("test-key", job.config.llm_api_key);
    cJSON_SetValuestring(cJSON_GetObjectItem(input, "base_url"), "https://other.invalid/v1");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, read_query(&job, input));
    TEST_ASSERT_EQUAL_STRING("credentials_required", job.error);
    TEST_ASSERT_EQUAL_STRING("", job.config.llm_api_key);
    cJSON_SetValuestring(cJSON_GetObjectItem(input, "api_key"), "new-key");
    TEST_ASSERT_EQUAL(ESP_OK, read_query(&job, input));
    cJSON_SetValuestring(cJSON_GetObjectItem(input, "base_url"), "https://models.invalid/v1?key=secret");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, read_query(&job, input));
    cJSON_SetValuestring(cJSON_GetObjectItem(input, "base_url"), "https://models.invalid/v1/");
    cJSON_SetValuestring(cJSON_GetObjectItem(input, "auth_type"), "none");
    TEST_ASSERT_EQUAL(ESP_OK, read_query(&job, input));
    TEST_ASSERT_EQUAL_STRING("", job.config.llm_api_key);
    TEST_ASSERT_EQUAL_STRING("https://models.invalid/v1", job.config.llm_base_url);
    cJSON_Delete(input);
}

TEST_CASE("model discovery bounds results, handles upstream errors and observes shutdown", "[http_server]")
{
    model_query_t job;
    reset_query(&job, "openai_compatible", "none");
    for (unsigned i = 0; i < 4; i++) {
        s_status = (int[]) {
            401, 404, 429, 302
        }[i];
        s_page = 0;
        job.error = NULL;
        cJSON *models = cJSON_CreateArray();
        TEST_ASSERT_NOT_EQUAL(ESP_OK, query_models(&job, models));
        TEST_ASSERT_EQUAL_STRING(((const char *[]) {
            "auth_failed", "unsupported", "rate_limited", "upstream_error"
        })[i], job.error);
        TEST_ASSERT_EQUAL(0, s_active);
        TEST_ASSERT_EQUAL_STRING("", s_auth_name);
        cJSON_Delete(models);
    }
    s_status = 200;
    s_page = 0;
    s_pages[0] = "{\"wrong\":[]}";
    cJSON *models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, query_models(&job, models));
    TEST_ASSERT_EQUAL(0, s_active);
    cJSON *page = cJSON_CreateObject();
    cJSON *data = cJSON_AddArrayToObject(page, "data");
    for (unsigned i = 0; i < MODEL_QUERY_MAX_MODELS + 1; i++) {
        char id[32];
        snprintf(id, sizeof(id), "model-%u", i);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", id);
        cJSON_AddItemToArray(data, item);
    }
    TEST_ASSERT_EQUAL(ESP_OK, append_models(&job, page, models));
    TEST_ASSERT_EQUAL(MODEL_QUERY_MAX_MODELS, cJSON_GetArraySize(models));
    TEST_ASSERT_TRUE(job.truncated);
    cJSON_Delete(page);
    cJSON_Delete(models);
    atomic_store(&s_owner.llm_models_stopping, true);
    page = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, read_page(&job, "https://models.invalid/models", &page));
    TEST_ASSERT_NULL(page);
    TEST_ASSERT_EQUAL(0, s_active);
}

TEST_CASE("model discovery supports image_gen backends, Gemini pagination, DashScope URL mapping and stored keys", "[http_server]")
{
    model_query_t job;
    reset_query(&job, "openai_images", "bearer");
    cJSON *models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_OK, query_models(&job, models));
    TEST_ASSERT_EQUAL_STRING("https://models.invalid/v1/models", s_url);
    TEST_ASSERT_EQUAL_STRING("Authorization", s_auth_name);
    TEST_ASSERT_EQUAL_STRING("Bearer test-key", s_auth_value);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(models));
    cJSON_Delete(models);

    reset_query(&job, "gemini", "api-key");
    strlcpy(job.config.llm_base_url, "https://generativelanguage.googleapis.com/v1beta", sizeof(job.config.llm_base_url));
    s_pages[0] = "{\"models\":[{\"name\":\"models/gemini-2.5-flash-image\"},{\"name\":\"models/gemini-2.5-flash-image\"}],\"nextPageToken\":\"tok/2\"}";
    s_pages[1] = "{\"models\":[{\"name\":\"models/gemini-3-pro-image-preview\"}]}";
    models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_OK, query_models(&job, models));
    TEST_ASSERT_EQUAL(2, s_page);
    TEST_ASSERT_NOT_NULL(strstr(s_url, "pageSize=20"));
    TEST_ASSERT_NOT_NULL(strstr(s_url, "pageToken=%74%6F%6B%2F%32"));
    TEST_ASSERT_EQUAL_STRING("x-goog-api-key", s_auth_name);
    TEST_ASSERT_EQUAL_STRING("test-key", s_auth_value);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(models));
    TEST_ASSERT_EQUAL_STRING("gemini-2.5-flash-image", cJSON_GetArrayItem(models, 0)->valuestring);
    TEST_ASSERT_EQUAL_STRING("gemini-3-pro-image-preview", cJSON_GetArrayItem(models, 1)->valuestring);
    cJSON_Delete(models);

    reset_query(&job, "dashscope", "bearer");
    strlcpy(job.config.llm_base_url, "https://dashscope.aliyuncs.com/api/v1", sizeof(job.config.llm_base_url));
    s_pages[0] = "{\"data\":[{\"id\":\"wan2.7-image\"},{\"id\":\"z-image-turbo\"}]}";
    models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_OK, query_models(&job, models));
    TEST_ASSERT_EQUAL_STRING("https://dashscope.aliyuncs.com/compatible-mode/v1/models", s_url);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(models));
    cJSON_Delete(models);

    reset_query(&job, "dashscope", "bearer");
    strlcpy(job.config.llm_base_url, "https://dashscope.aliyuncs.com/compatible-mode/v1", sizeof(job.config.llm_base_url));
    models = cJSON_CreateArray();
    TEST_ASSERT_EQUAL(ESP_OK, query_models(&job, models));
    TEST_ASSERT_EQUAL_STRING("https://dashscope.aliyuncs.com/compatible-mode/v1/models", s_url);
    cJSON_Delete(models);

    reset_query(&job, "dashscope", "bearer");
    strlcpy(s_saved_image_gen.backend_type, "dashscope", sizeof(s_saved_image_gen.backend_type));
    strlcpy(s_saved_image_gen.base_url, "https://dashscope.aliyuncs.com/api/v1", sizeof(s_saved_image_gen.base_url));
    strlcpy(s_saved_image_gen.api_key, "img-secret", sizeof(s_saved_image_gen.api_key));
    s_saved_image_gen.auth_type[0] = '\0';
    cJSON *input = cJSON_CreateObject();
    cJSON_AddStringToObject(input, "base_url", "https://dashscope.aliyuncs.com/api/v1");
    cJSON_AddStringToObject(input, "backend_type", "dashscope");
    cJSON_AddStringToObject(input, "auth_type", "bearer");
    cJSON_AddStringToObject(input, "api_key", MODEL_SECRET_PLACEHOLDER);
    TEST_ASSERT_EQUAL(ESP_OK, read_query(&job, input));
    TEST_ASSERT_EQUAL_STRING("img-secret", job.config.llm_api_key);
    cJSON_SetValuestring(cJSON_GetObjectItem(input, "base_url"), "https://other.invalid/api/v1");
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, read_query(&job, input));
    TEST_ASSERT_EQUAL_STRING("credentials_required", job.error);
    TEST_ASSERT_EQUAL_STRING("", job.config.llm_api_key);
    cJSON_Delete(input);
}
