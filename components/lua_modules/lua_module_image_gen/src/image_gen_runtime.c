/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "image_gen_internal.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_utils_file.h"
#include "esp_random.h"
#include "esp_timer.h"

#define IMAGE_GEN_MAGIC_HEADER_BYTES 12U
#define IMAGE_GEN_TEMP_SUFFIX_CAP    32U
#define IMAGE_GEN_TEMP_RETRIES       8U

static bool string_is_empty(const char *value)
{
    return !value || value[0] == '\0';
}

char *image_gen_format(const char *format, ...)
{
    va_list args;
    va_list copy;
    if (!format) {
        return NULL;
    }
    va_start(args, format);
    va_copy(copy, args);
    int required = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (required < 0) {
        va_end(args);
        return NULL;
    }
    char *buffer = calloc(1, (size_t)required + 1);
    if (buffer) {
        vsnprintf(buffer, (size_t)required + 1, format, args);
    }
    va_end(args);
    return buffer;
}

char *image_gen_join_url(const char *base_url, const char *path)
{
    if (string_is_empty(base_url) || string_is_empty(path)) {
        return NULL;
    }
    bool base_has_slash = base_url[strlen(base_url) - 1] == '/';
    bool path_has_slash = path[0] == '/';
    if (base_has_slash && path_has_slash) {
        return image_gen_format("%s%s", base_url, path + 1);
    }
    return image_gen_format((!base_has_slash && !path_has_slash) ? "%s/%s" : "%s%s", base_url, path);
}

void image_gen_error_set(image_gen_error_t *err, const char *code, const char *format, ...)
{
    if (!err || err->code) {
        return;
    }
    err->code = code ? code : "provider_error";
    if (!format) {
        return;
    }
    va_list args;
    va_list copy;
    va_start(args, format);
    va_copy(copy, args);
    int required = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (required >= 0) {
        err->message = calloc(1, (size_t)required + 1);
        if (err->message) {
            vsnprintf(err->message, (size_t)required + 1, format, args);
        }
    }
    va_end(args);
}

esp_err_t image_gen_set_oom(image_gen_error_t *err)
{
    image_gen_error_set(err, "no_memory", "out of memory");
    return ESP_ERR_NO_MEM;
}

void image_gen_error_clear(image_gen_error_t *err)
{
    if (!err) {
        return;
    }
    free(err->message);
    err->message = NULL;
    err->code = NULL;
}

void image_gen_result_clear(image_gen_result_t *result)
{
    if (!result) {
        return;
    }
    free(result->revised_prompt);
    memset(result, 0, sizeof(*result));
}

uint32_t image_gen_remaining_ms(int64_t deadline_us,
                                uint32_t max_timeout_ms,
                                uint32_t (*remaining_fn)(void *ctx, uint32_t maximum),
                                bool (*stop_fn)(void *ctx),
                                void *ctx)
{
    if (stop_fn && stop_fn(ctx)) {
        return 0;
    }
    int64_t left_us = deadline_us - esp_timer_get_time();
    if (left_us <= 0) {
        return 0;
    }
    uint32_t local_ms = (uint32_t)((left_us + 999) / 1000);
    if (local_ms > max_timeout_ms) {
        local_ms = max_timeout_ms;
    }
    if (remaining_fn) {
        uint32_t host_ms = remaining_fn(ctx, local_ms);
        if (host_ms < local_ms) {
            local_ms = host_ms;
        }
    }
    return local_ms;
}

void image_gen_settings_to_config(const image_gen_settings_t *settings, image_gen_config_t *config)
{
    if (!settings || !config) {
        return;
    }
    *config = (image_gen_config_t) {
        .api_key = settings->image_gen_api_key,
        .backend_type = settings->image_gen_backend_type,
        .model = settings->image_gen_model,
        .base_url = settings->image_gen_base_url,
        .auth_type = settings->image_gen_auth_type,
        .timeout_ms = (uint32_t)strtoul(settings->image_gen_timeout_ms, NULL, 10),
    };
}

const char *image_gen_backend_name(image_gen_backend_t backend)
{
    switch (backend) {
    case IMAGE_GEN_BACKEND_OPENAI_IMAGES:
        return "openai_images";
    case IMAGE_GEN_BACKEND_GEMINI:
        return "gemini";
    case IMAGE_GEN_BACKEND_DASHSCOPE:
        return "dashscope";
    default:
        return "unknown";
    }
}

static esp_err_t parse_backend(const char *backend_type, image_gen_backend_t *out_backend, image_gen_error_t *err)
{
    if (strcmp(backend_type, "openai_images") == 0) {
        *out_backend = IMAGE_GEN_BACKEND_OPENAI_IMAGES;
        return ESP_OK;
    }
    if (strcmp(backend_type, "gemini") == 0) {
        *out_backend = IMAGE_GEN_BACKEND_GEMINI;
        return ESP_OK;
    }
    if (strcmp(backend_type, "dashscope") == 0) {
        *out_backend = IMAGE_GEN_BACKEND_DASHSCOPE;
        return ESP_OK;
    }
    image_gen_error_set(err, "unsupported", "unsupported backend: %s", backend_type);
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t image_gen_runtime_create(const image_gen_config_t *config,
                                   image_gen_runtime_handle_t *ret_handle,
                                   image_gen_error_t *err)
{
    if (ret_handle) {
        *ret_handle = NULL;
    }
    if (!config || !ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    bool auth_none = !string_is_empty(config->auth_type) && strcmp(config->auth_type, "none") == 0;
    bool bad_auth = !string_is_empty(config->auth_type) &&
                    strcmp(config->auth_type, "bearer") != 0 &&
                    strcmp(config->auth_type, "api-key") != 0 &&
                    !auth_none;
    if (config->timeout_ms > (uint32_t)INT_MAX || bad_auth ||
            (!auth_none && string_is_empty(config->api_key)) ||
            string_is_empty(config->backend_type) ||
            string_is_empty(config->model) ||
            string_is_empty(config->base_url) ||
            (strncmp(config->base_url, "http://", 7) != 0 && strncmp(config->base_url, "https://", 8) != 0)) {
        image_gen_error_set(err, "invalid_args", "invalid image_gen config");
        return ESP_ERR_INVALID_ARG;
    }

    image_gen_runtime_handle_t runtime = calloc(1, sizeof(*runtime));
    if (!runtime) {
        return image_gen_set_oom(err);
    }

    esp_err_t parse_err = parse_backend(config->backend_type, &runtime->backend, err);
    if (parse_err != ESP_OK) {
        free(runtime);
        return parse_err;
    }

    const char *default_auth = (runtime->backend == IMAGE_GEN_BACKEND_GEMINI) ? "api-key" : "bearer";
    runtime->api_key = strdup(config->api_key ? config->api_key : "");
    runtime->model = strdup(config->model);
    runtime->base_url = strdup(config->base_url);
    runtime->auth_type = strdup(string_is_empty(config->auth_type) ? default_auth : config->auth_type);
    runtime->timeout_ms = config->timeout_ms ? config->timeout_ms : IMAGE_GEN_DEFAULT_TIMEOUT_MS;
    if (runtime->timeout_ms > IMAGE_GEN_MAX_TIMEOUT_MS) {
        runtime->timeout_ms = IMAGE_GEN_MAX_TIMEOUT_MS;
    }
    runtime->max_input_bytes = config->max_input_bytes ? config->max_input_bytes : IMAGE_GEN_DEFAULT_MAX_INPUT_BYTES;
    runtime->max_output_bytes = config->max_output_bytes ? config->max_output_bytes : IMAGE_GEN_DEFAULT_MAX_OUTPUT_BYTES;

    if (!runtime->api_key || !runtime->model || !runtime->base_url || !runtime->auth_type) {
        image_gen_runtime_delete(runtime);
        return image_gen_set_oom(err);
    }

    *ret_handle = runtime;
    return ESP_OK;
}

void image_gen_runtime_delete(image_gen_runtime_handle_t handle)
{
    if (!handle) {
        return;
    }
    free(handle->api_key);
    handle->api_key = NULL;
    free(handle->model);
    handle->model = NULL;
    free(handle->base_url);
    handle->base_url = NULL;
    free(handle->auth_type);
    handle->auth_type = NULL;
    free(handle);
}

esp_err_t image_gen_detect_mime(const char *path, char *out_mime, size_t out_mime_size)
{
    if (!path || !out_mime || out_mime_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out_mime[0] = '\0';

    FILE *file = fopen(path, "rb");
    if (!file) {
        return ESP_FAIL;
    }
    uint8_t hdr[IMAGE_GEN_MAGIC_HEADER_BYTES] = {0};
    size_t n = fread(hdr, 1, sizeof(hdr), file);
    fclose(file);

    static const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    const char *mime = NULL;
    if (n >= sizeof(png_sig) && memcmp(hdr, png_sig, sizeof(png_sig)) == 0) {
        mime = "image/png";
    } else if (n >= 3 && hdr[0] == 0xFF && hdr[1] == 0xD8 && hdr[2] == 0xFF) {
        mime = "image/jpeg";
    } else if (n >= 12 && memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WEBP", 4) == 0) {
        mime = "image/webp";
    }
    if (!mime) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    strlcpy(out_mime, mime, out_mime_size);
    return ESP_OK;
}

static esp_err_t make_temp_path(const char *output_path, char **out_temp_path)
{
    *out_temp_path = NULL;
    size_t len = strlen(output_path);
    char *temp = calloc(1, len + IMAGE_GEN_TEMP_SUFFIX_CAP);
    if (!temp) {
        return ESP_ERR_NO_MEM;
    }
    for (unsigned attempt = 0; attempt < IMAGE_GEN_TEMP_RETRIES; ++attempt) {
        snprintf(temp, len + IMAGE_GEN_TEMP_SUFFIX_CAP, "%s.ig%08x", output_path, (unsigned)esp_random());
        struct stat st = {0};
        if (stat(temp, &st) != 0) {
            *out_temp_path = temp;
            return ESP_OK;
        }
    }
    free(temp);
    return ESP_FAIL;
}

static esp_err_t commit_temp_file(const char *temp_path, const char *output_path, image_gen_error_t *err)
{
    if (rename(temp_path, output_path) == 0) {
        return ESP_OK;
    }
    /* FATFS refuses rename over an existing file; swap via a sibling backup path. */
    char *backup = image_gen_format("%s.igbak", output_path);
    if (!backup) {
        return image_gen_set_oom(err);
    }
    (void)unlink(backup);
    if (rename(output_path, backup) != 0) {
        free(backup);
        image_gen_error_set(err, "write_failed", "replace output failed");
        return ESP_FAIL;
    }
    if (rename(temp_path, output_path) != 0) {
        (void)rename(backup, output_path);
        free(backup);
        image_gen_error_set(err, "write_failed", "commit output failed");
        return ESP_FAIL;
    }
    (void)unlink(backup);
    free(backup);
    return ESP_OK;
}

esp_err_t image_gen_runtime_execute(const image_gen_runtime_t *runtime,
                                    const image_gen_request_t *request,
                                    image_gen_result_t *out_result,
                                    image_gen_error_t *err)
{
    if (out_result) {
        memset(out_result, 0, sizeof(*out_result));
    }
    if (!runtime || !request || !out_result || !err ||
            string_is_empty(request->prompt) || string_is_empty(request->output_path)) {
        image_gen_error_set(err, "invalid_args", "invalid request");
        return ESP_ERR_INVALID_ARG;
    }

    if (claw_utils_file_make_parent_dirs(request->output_path) != ESP_OK) {
        image_gen_error_set(err, "write_failed", "mkdir failed");
        return ESP_FAIL;
    }

    char *temp_path = NULL;
    esp_err_t ret = make_temp_path(request->output_path, &temp_path);
    if (ret != ESP_OK) {
        if (ret == ESP_ERR_NO_MEM) {
            return image_gen_set_oom(err);
        }
        image_gen_error_set(err, "write_failed", "temp path failed");
        return ret;
    }

    switch (runtime->backend) {
    case IMAGE_GEN_BACKEND_OPENAI_IMAGES:
        ret = image_gen_openai_execute(runtime, request, temp_path, out_result, err);
        break;
    case IMAGE_GEN_BACKEND_GEMINI:
        ret = image_gen_gemini_execute(runtime, request, temp_path, out_result, err);
        break;
    case IMAGE_GEN_BACKEND_DASHSCOPE:
        ret = image_gen_dashscope_execute(runtime, request, temp_path, out_result, err);
        break;
    default:
        image_gen_error_set(err, "unsupported", "unsupported backend");
        ret = ESP_ERR_NOT_SUPPORTED;
        break;
    }

    if (ret == ESP_OK && runtime->stop_requested && runtime->stop_requested(runtime->execution_ctx)) {
        image_gen_error_set(err, "cancelled", "cancelled");
        ret = ESP_ERR_INVALID_STATE;
    }

    if (ret == ESP_OK) {
        if (image_gen_detect_mime(temp_path, out_result->mime_type, sizeof(out_result->mime_type)) != ESP_OK) {
            strlcpy(out_result->mime_type, "application/octet-stream", sizeof(out_result->mime_type));
        }
        ret = commit_temp_file(temp_path, request->output_path, err);
    }

    if (ret != ESP_OK) {
        (void)unlink(temp_path);
        image_gen_result_clear(out_result);
    }
    free(temp_path);
    return ret;
}
