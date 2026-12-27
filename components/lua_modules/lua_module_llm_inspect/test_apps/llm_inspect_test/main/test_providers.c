/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "llm_inspect_internal.h"
#include "mock_http_client.h"
#include "unity.h"

static bool s_incomplete;
static bool s_anthropic;
static bool s_mock_media;
static bool s_mock_post_json;
static lua_llm_inspect_handle_t s_inspect_module;
static llm_inspect_config_t s_inspect_config;

esp_err_t __real_llm_inspect_media_load(const char *path, size_t limit, llm_inspect_media_t *media, char **error);
esp_err_t __real_llm_inspect_http_post_json(const llm_inspect_http_request_t *request,
                                            llm_inspect_http_response_t *response,
                                            char **error);

esp_err_t __wrap_llm_inspect_media_load(const char *path, size_t limit, llm_inspect_media_t *media, char **error)
{
    if (!s_mock_media) {
        return __real_llm_inspect_media_load(path, limit, media, error);
    }
    (void)path;
    (void)limit;
    (void)error;
    media->base64_data = strdup("AA==");
    strcpy(media->mime_type, "image/png");
    media->original_size = 1;
    return media->base64_data ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t __wrap_llm_inspect_http_post_json(const llm_inspect_http_request_t *request,
                                            llm_inspect_http_response_t *response,
                                            char **error)
{
    if (!s_mock_post_json) {
        return __real_llm_inspect_http_post_json(request, response, error);
    }
    cJSON *root = cJSON_Parse(request->body);
    assert(root && !strcmp(request->auth_type, "none"));
    if (s_anthropic) {
        assert(strstr(request->url, "/messages"));
        assert(request->header_count == 1 && !strcmp(request->headers[0].name, "anthropic-version"));
        response->body = strdup("{\"content\":[{\"type\":\"text\",\"text\":\"image\"}]}");
    } else {
        assert(strstr(request->url, "/responses"));
        assert(!cJSON_GetObjectItem(root, "messages"));
        assert(cJSON_GetNumberValue(cJSON_GetObjectItem(root, "max_output_tokens")) == 100);
        cJSON *user = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "input"), 1);
        cJSON *parts = cJSON_GetObjectItem(user, "content");
        assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(parts, 0), "type")), "input_text"));
        assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(parts, 1), "image_url")), "data:image/png;base64,AA=="));
        response->body = strdup(s_incomplete ? "{\"status\":\"incomplete\",\"output\":[]}" :
                                "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"image\"}]}]}");
    }
    cJSON_Delete(root);
    return ESP_OK;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    s_inspect_config = (llm_inspect_config_t) {
        .backend_type = "openai_responses",
        .model = "old",
        .base_url = "https://allowed.test/v1",
        .auth_type = "none",
        .supports_vision = true,
    };
    return lua_module_llm_inspect_register(runtime, &s_inspect_config, &s_inspect_module);
}

void claw_test_case_setup(void)
{
    s_mock_media = false;
    s_mock_post_json = false;
    s_inspect_module = NULL;
    mock_http_reset();
}

void claw_test_case_teardown(void)
{
    s_mock_media = false;
    s_mock_post_json = false;
    mock_http_reset();
    esp_err_t err = claw_test_lua_end();
    s_inspect_module = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
}

TEST_CASE("inspect providers convert images, native content, incomplete errors and explicit auth", "[llm_inspect]")
{
    s_mock_media = true;
    s_mock_post_json = true;
    s_incomplete = false;
    for (int mode = 0; mode < 2; mode++) {
        s_anthropic = mode;
        llm_inspect_config_t config = {
            .backend_type = s_anthropic ? "anthropic_compatible" : "openai_responses",
            .model = "model",
            .base_url = "http://localhost/v1",
            .auth_type = "none",
            .max_tokens = 100,
            .supports_vision = true,
        };
        llm_inspect_runtime_handle_t runtime = NULL;
        char *error = NULL;
        char *text = NULL;
        TEST_ASSERT_EQUAL(ESP_OK, llm_inspect_runtime_create(&config, &runtime, &error));
        TEST_ASSERT_EQUAL(ESP_OK, llm_inspect_runtime_infer_image(runtime, "/image.png", "system", "describe", &text, &error));
        TEST_ASSERT_EQUAL_STRING("image", text);
        free(text);
        text = NULL;
        if (!s_anthropic) {
            s_incomplete = true;
            TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                              llm_inspect_runtime_infer_image(runtime, "/image.png", "system", "describe", &text, &error));
            TEST_ASSERT_NULL(text);
            TEST_ASSERT_NOT_NULL(error);
            free(error);
            error = NULL;
        }
        llm_inspect_runtime_delete(runtime);
    }
    s_mock_media = false;
    s_mock_post_json = false;
}

TEST_CASE("llm_inspect Lua module handles concurrency, hot reconfigure, errors, timeout and cancel", "[llm_inspect]")
{
    const claw_test_lua_config_t fixture = {.install = install};
    claw_test_lua_begin(&fixture);
    TEST_ASSERT_NOT_NULL(s_inspect_module);

    char image_path[256];
    TEST_ASSERT(snprintf(image_path, sizeof(image_path), "%s/image.png", claw_test_runner_root()) < (int)sizeof(image_path));
    FILE *file = fopen(image_path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_EQUAL(1, fwrite("x", 1, 1, file));
    TEST_ASSERT_EQUAL(0, fclose(file));

    char code[384];
    TEST_ASSERT(snprintf(code, sizeof(code),
                         "return require('llm_inspect').inspect_image({path=[=[%s]=],prompt='describe'})",
                         image_path) < (int)sizeof(code));

    mock_http_pause_inspection(true);
    claw_lua_job_id_t id;
    claw_test_lua_submit_code(code, NULL, id);
    for (unsigned i = 0; i < 5000 && !mock_http_inspection_started(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mock_http_inspection_started());

    s_inspect_config.model = "new";
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_llm_inspect_configure(s_inspect_module, &s_inspect_config));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "busy");
    mock_http_pause_inspection(false);
    claw_test_lua_wait(id, CLAW_LUA_JOB_DONE, "\"value\":\"old\"");
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, "\"value\":\"new\"");

    s_inspect_config.model = "nul";
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_llm_inspect_configure(s_inspect_module, &s_inspect_config));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "inference_failed");

    s_inspect_config.model = "oversized";
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_llm_inspect_configure(s_inspect_module, &s_inspect_config));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "inference_failed");

    s_inspect_config.model = "new";
    s_inspect_config.timeout_ms = 10;
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_llm_inspect_configure(s_inspect_module, &s_inspect_config));
    mock_http_pause_inspection(true);
    claw_test_lua_submit_code(code, NULL, id);
    for (unsigned i = 0; i < 5000 && !mock_http_inspection_started(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mock_http_inspection_started());
    vTaskDelay(pdMS_TO_TICKS(30));
    mock_http_pause_inspection(false);
    claw_test_lua_wait(id, CLAW_LUA_JOB_FAILED, "inference_failed");

    s_inspect_config.timeout_ms = 1000;
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_llm_inspect_configure(s_inspect_module, &s_inspect_config));
    mock_http_pause_inspection(true);
    claw_test_lua_submit_code(code, NULL, id);
    for (unsigned i = 0; i < 5000 && !mock_http_inspection_started(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    TEST_ASSERT_TRUE(mock_http_inspection_started());
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_cancel(claw_test_lua_runtime(), CLAW_LUA_JOB_BY_ID, id, claw_test_lua_context(), NULL));
    mock_http_pause_inspection(false);
    claw_test_lua_wait(id, CLAW_LUA_JOB_STOPPED, NULL);

    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_DONE, NULL);
    claw_test_lua_expect_code("return require('llm_inspect').inspect_image({path='/etc/passwd',prompt='describe'})",
                              NULL, CLAW_LUA_JOB_FAILED, "path_denied");

    llm_inspect_config_t empty = {0};
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_llm_inspect_configure(s_inspect_module, &empty));
    claw_test_lua_expect_code(code, NULL, CLAW_LUA_JOB_FAILED, "not_configured");
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
}
