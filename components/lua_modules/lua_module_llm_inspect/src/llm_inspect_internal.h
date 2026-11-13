/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#include "lua_module_llm_inspect.h"

typedef enum {
    LLM_INSPECT_BACKEND_OPENAI_COMPATIBLE = 0,
    LLM_INSPECT_BACKEND_ANTHROPIC_COMPATIBLE = 1,
    LLM_INSPECT_BACKEND_OPENAI_RESPONSES = 2,
} llm_inspect_backend_t;

struct llm_inspect_runtime {
    char *api_key;
    char *model;
    char *base_url;
    char *auth_type;
    char *max_tokens_field;
    llm_inspect_backend_t backend;
    uint32_t timeout_ms;
    uint32_t max_tokens;
    size_t image_max_bytes;
    bool supports_vision;
    bool image_remote_url_only;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    void *execution_ctx;
};

typedef struct llm_inspect_runtime *llm_inspect_runtime_handle_t;

typedef struct {
    char *base64_data;
    char mime_type[16];
    size_t original_size;
} llm_inspect_media_t;

typedef struct {
    const char *name;
    const char *value;
} llm_inspect_http_header_t;

typedef struct {
    const char *url;
    const char *body;
    const char *api_key;
    const char *auth_type;
    uint32_t timeout_ms;
    const llm_inspect_http_header_t *headers;
    size_t header_count;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    void *execution_ctx;
} llm_inspect_http_request_t;

typedef struct {
    char *body;
    int status_code;
} llm_inspect_http_response_t;

esp_err_t llm_inspect_runtime_create(const llm_inspect_config_t *config,
                                         llm_inspect_runtime_handle_t *ret_handle,
                                         char **out_error_message);
void llm_inspect_runtime_delete(llm_inspect_runtime_handle_t handle);
esp_err_t llm_inspect_runtime_infer_image(llm_inspect_runtime_handle_t handle,
                                              const char *path,
                                              const char *system_prompt,
                                              const char *user_prompt,
                                              char **out_text,
                                              char **out_error_message);

esp_err_t llm_inspect_media_load(const char *path,
                                     size_t image_max_bytes,
                                     llm_inspect_media_t *out_media,
                                     char **out_error_message);
void llm_inspect_media_free(llm_inspect_media_t *media);

esp_err_t llm_inspect_http_post_json(const llm_inspect_http_request_t *request,
                                         llm_inspect_http_response_t *out_response,
                                         char **out_error_message);
void llm_inspect_http_response_free(llm_inspect_http_response_t *response);

esp_err_t llm_inspect_openai_infer(const struct llm_inspect_runtime *runtime,
                                       const llm_inspect_media_t *media,
                                       const char *system_prompt,
                                       const char *user_prompt,
                                       char **out_text,
                                       char **out_error_message);
esp_err_t llm_inspect_anthropic_infer(const struct llm_inspect_runtime *runtime,
                                          const llm_inspect_media_t *media,
                                          const char *system_prompt,
                                          const char *user_prompt,
                                          char **out_text,
                                          char **out_error_message);

char *llm_inspect_format(const char *format, ...);
char *llm_inspect_join_url(const char *base_url, const char *path);
