/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "lua_module_image_gen.h"

#define IMAGE_GEN_DEFAULT_TIMEOUT_MS        (120U * 1000U)
#define IMAGE_GEN_MAX_TIMEOUT_MS            (300U * 1000U)
#define IMAGE_GEN_DEFAULT_MAX_INPUT_BYTES   (2U * 1024U * 1024U)
#define IMAGE_GEN_DEFAULT_MAX_OUTPUT_BYTES  (8U * 1024U * 1024U)
#define IMAGE_GEN_MAX_PROMPT_BYTES          16384U
#define IMAGE_GEN_MAX_OPTION_BYTES          32U
#define IMAGE_GEN_MAX_REDIRECTS             3U

typedef enum {
    IMAGE_GEN_BACKEND_OPENAI_IMAGES = 0,
    IMAGE_GEN_BACKEND_GEMINI,
    IMAGE_GEN_BACKEND_DASHSCOPE,
} image_gen_backend_t;

typedef struct image_gen_runtime {
    char *api_key;
    char *model;
    char *base_url;
    char *auth_type;
    image_gen_backend_t backend;
    uint32_t timeout_ms;
    size_t max_input_bytes;
    size_t max_output_bytes;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    bool (*stop_requested)(void *ctx);
    void (*on_progress)(void *ctx, size_t bytes);
    void *execution_ctx;
} image_gen_runtime_t;

typedef image_gen_runtime_t *image_gen_runtime_handle_t;

typedef struct {
    const char *prompt;
    const char *output_path;
    const char *image_path;      /* NULL for text-to-image generate */
    const char *mask_path;       /* Optional PNG mask for edit */
    const char *size;            /* Optional, e.g. "1024x1024" */
    const char *quality;         /* Optional, e.g. "low", "medium", "high" */
    const char *format;          /* Optional, "jpeg", "png", or "webp" */
    const char *response_format; /* Optional, "b64_json" or "url" */
    const char *background;      /* Optional, e.g. "transparent", "opaque", "auto" */
    uint32_t timeout_ms;         /* 0 uses runtime default */
    size_t max_output_bytes;     /* 0 uses runtime default */
} image_gen_request_t;

typedef struct {
    char mime_type[32];
    size_t bytes;
    char *revised_prompt;
} image_gen_result_t;

typedef struct {
    const char *code;
    char *message;
} image_gen_error_t;

typedef struct {
    const char *name;
    const char *value;
} image_gen_form_field_t;

typedef struct {
    const char *field_name;
    const char *file_path;
    const char *filename;
    const char *content_type;
    size_t file_size;
} image_gen_form_file_t;

typedef struct {
    const char *name;
    const char *value;
} image_gen_http_header_t;

typedef struct {
    const char *url;
    const char *api_key;
    const char *auth_type;
    const char *api_key_header_name;         /* Optional override for "api-key" auth (defaults to "X-API-Key") */
    const image_gen_http_header_t *extra_headers;
    size_t extra_header_count;
    const char *json_body;                   /* Non-NULL for plain JSON POST */
    const char *json_prefix;                 /* Non-NULL with json_file_path + json_suffix for streamed b64 JSON POST */
    const char *json_file_path;
    size_t json_file_size;
    const char *json_suffix;
    const image_gen_form_field_t *fields;    /* Non-NULL for multipart POST */
    size_t field_count;
    const image_gen_form_file_t *files;
    size_t file_count;
    const char *stream_b64_key;              /* JSON key to stream-decode as base64 (e.g. "b64_json", "data"), or NULL */
    bool stream_b64_require_inline_data;     /* When true, only stream-decode inside inlineData / inline_data object */
    const char *temp_output_path;            /* Exclusive temp path for streamed b64 decoding (when stream_b64_key != NULL) */
    size_t max_output_bytes;
    uint32_t timeout_ms;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    bool (*stop_requested)(void *ctx);
    void (*on_progress)(void *ctx, size_t bytes);
    void *execution_ctx;
} image_gen_http_post_t;

typedef struct {
    char *meta_json;       /* Compact JSON with streamed base64 payload stripped */
    bool wrote_b64_file;
    size_t written_bytes;
    int status_code;
} image_gen_http_post_result_t;

typedef struct {
    const char *url;
    const char *api_key;
    const char *auth_type;
    const char *api_key_header_name;
    uint32_t timeout_ms;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    bool (*stop_requested)(void *ctx);
    void *execution_ctx;
} image_gen_http_get_json_t;

typedef struct {
    const char *url;
    const char *temp_output_path;
    size_t max_output_bytes;
    uint32_t timeout_ms;
    uint32_t (*remaining_ms)(void *ctx, uint32_t maximum);
    bool (*stop_requested)(void *ctx);
    void (*on_progress)(void *ctx, size_t bytes);
    void *execution_ctx;
} image_gen_http_download_t;

const char *image_gen_backend_name(image_gen_backend_t backend);
char *image_gen_format(const char *format, ...);
char *image_gen_join_url(const char *base_url, const char *path);
void image_gen_error_set(image_gen_error_t *err, const char *code, const char *format, ...);
esp_err_t image_gen_set_oom(image_gen_error_t *err);
void image_gen_error_clear(image_gen_error_t *err);
void image_gen_result_clear(image_gen_result_t *result);
uint32_t image_gen_remaining_ms(int64_t deadline_us,
                                uint32_t max_timeout_ms,
                                uint32_t (*remaining_fn)(void *ctx, uint32_t maximum),
                                bool (*stop_fn)(void *ctx),
                                void *ctx);

esp_err_t image_gen_runtime_create(const image_gen_config_t *config,
                                   image_gen_runtime_handle_t *ret_handle,
                                   image_gen_error_t *err);
void image_gen_runtime_delete(image_gen_runtime_handle_t handle);
esp_err_t image_gen_runtime_execute(const image_gen_runtime_t *runtime,
                                    const image_gen_request_t *request,
                                    image_gen_result_t *out_result,
                                    image_gen_error_t *err);

esp_err_t image_gen_openai_execute(const image_gen_runtime_t *runtime,
                                   const image_gen_request_t *request,
                                   const char *temp_output_path,
                                   image_gen_result_t *out_result,
                                   image_gen_error_t *err);

esp_err_t image_gen_gemini_execute(const image_gen_runtime_t *runtime,
                                   const image_gen_request_t *request,
                                   const char *temp_output_path,
                                   image_gen_result_t *out_result,
                                   image_gen_error_t *err);

esp_err_t image_gen_dashscope_execute(const image_gen_runtime_t *runtime,
                                      const image_gen_request_t *request,
                                      const char *temp_output_path,
                                      image_gen_result_t *out_result,
                                      image_gen_error_t *err);

esp_err_t image_gen_http_post(const image_gen_http_post_t *req,
                              image_gen_http_post_result_t *out_res,
                              image_gen_error_t *err);
void image_gen_http_post_result_clear(image_gen_http_post_result_t *res);

esp_err_t image_gen_http_get_json(const image_gen_http_get_json_t *req,
                                  char **out_json,
                                  int *out_status,
                                  image_gen_error_t *err);

esp_err_t image_gen_http_download(const image_gen_http_download_t *req,
                                  size_t *out_bytes,
                                  image_gen_error_t *err);

esp_err_t image_gen_detect_mime(const char *path, char *out_mime, size_t out_mime_size);
