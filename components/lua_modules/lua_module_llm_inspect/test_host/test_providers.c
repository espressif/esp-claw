/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "llm_inspect_internal.h"
#include "cJSON.h"

static bool incomplete;
static bool anthropic;
esp_err_t llm_inspect_media_load(const char *path, size_t limit, llm_inspect_media_t *media, char **error)
{
    media->base64_data = strdup("AA=="); strcpy(media->mime_type, "image/png"); return ESP_OK;
}

void llm_inspect_media_free(llm_inspect_media_t *media)
{
    free(media->base64_data);
}

void llm_inspect_http_response_free(llm_inspect_http_response_t *response)
{
    free(response->body);
}

esp_err_t llm_inspect_http_post_json(const llm_inspect_http_request_t *request, llm_inspect_http_response_t *response, char **error)
{
    cJSON *root = cJSON_Parse(request->body);
    assert(root && !strcmp(request->auth_type, "none"));
    if (anthropic) {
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
        response->body = strdup(incomplete ? "{\"status\":\"incomplete\",\"output\":[]}" :
                                "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"image\"}]}]}");
    }
    cJSON_Delete(root); return ESP_OK;
}

int main(void)
{
    for (int mode = 0; mode < 2; mode++) {
        anthropic = mode;
        llm_inspect_config_t config = {.backend_type = anthropic ? "anthropic_compatible" : "openai_responses",
                                       .model = "model", .base_url = "http://localhost/v1", .auth_type = "none", .max_tokens = 100, .supports_vision = true
                                      };
        llm_inspect_runtime_handle_t runtime = NULL;
        char *error = NULL,*text = NULL;
        assert(llm_inspect_runtime_create(&config, &runtime, &error) == ESP_OK);
        assert(llm_inspect_runtime_infer_image(runtime, "/image.png", "system", "describe", &text, &error) == ESP_OK);
        assert(!strcmp(text, "image")); free(text); text = NULL;
        if (!anthropic) {
            incomplete = true;
            assert(llm_inspect_runtime_infer_image(runtime, "/image.png", "system", "describe", &text, &error) == ESP_ERR_INVALID_RESPONSE);
            assert(!text && error); free(error); error = NULL;
        }
        llm_inspect_runtime_delete(runtime);
    }
    return 0;
}
