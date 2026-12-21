/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "image_gen_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_utils_file.h"
#include "esp_log.h"
#include "esp_random.h"

static const char *TAG = "image_gen";

#define IMAGE_GEN_PROBE_HEADER_BYTES 64U
#define IMAGE_GEN_JPEG_SCAN_LIMIT    65536U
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
    if (!base_has_slash && !path_has_slash) {
        return image_gen_format("%s/%s", base_url, path);
    }
    return image_gen_format("%s%s", base_url, path);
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
    image_gen_error_set(err, "unsupported", "Unsupported image generation backend: %s", backend_type);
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
    if (config->timeout_ms > (uint32_t)INT_MAX) {
        image_gen_error_set(err, "invalid_args", "Image generation timeout exceeds limit");
        return ESP_ERR_INVALID_ARG;
    }
    bool auth_none = !string_is_empty(config->auth_type) && strcmp(config->auth_type, "none") == 0;
    if ((!auth_none && string_is_empty(config->api_key)) ||
            string_is_empty(config->backend_type) ||
            string_is_empty(config->model) ||
            string_is_empty(config->base_url)) {
        image_gen_error_set(err, "invalid_args", "Image generation backend, model, base URL and credentials are required");
        return ESP_ERR_INVALID_ARG;
    }
    if (strncmp(config->base_url, "http://", 7) != 0 && strncmp(config->base_url, "https://", 8) != 0) {
        image_gen_error_set(err, "invalid_args", "Image generation base URL must use HTTP or HTTPS");
        return ESP_ERR_INVALID_ARG;
    }
    if (!string_is_empty(config->auth_type) &&
            strcmp(config->auth_type, "bearer") != 0 &&
            strcmp(config->auth_type, "api-key") != 0 &&
            strcmp(config->auth_type, "none") != 0) {
        image_gen_error_set(err, "invalid_args", "Unsupported image generation auth type");
        return ESP_ERR_INVALID_ARG;
    }

    image_gen_runtime_handle_t runtime = calloc(1, sizeof(*runtime));
    if (!runtime) {
        image_gen_error_set(err, "no_memory", "Out of memory allocating image generation runtime");
        return ESP_ERR_NO_MEM;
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
        image_gen_error_set(err, "no_memory", "Out of memory copying image generation configuration");
        return ESP_ERR_NO_MEM;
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

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le24(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static void probe_jpeg_dimensions(FILE *file, uint32_t *out_width, uint32_t *out_height)
{
    if (fseek(file, 2, SEEK_SET) != 0) {
        return;
    }
    size_t scanned = 2;
    while (scanned < IMAGE_GEN_JPEG_SCAN_LIMIT) {
        int c = fgetc(file);
        if (c == EOF) {
            return;
        }
        scanned++;
        if (c != 0xFF) {
            continue;
        }
        int marker = fgetc(file);
        while (marker == 0xFF) {
            scanned++;
            marker = fgetc(file);
        }
        if (marker == EOF) {
            return;
        }
        scanned++;
        if (marker == 0xD9 || marker == 0xDA) {
            return;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) {
            continue;
        }
        uint8_t len_buf[2];
        if (fread(len_buf, 1, 2, file) != 2) {
            return;
        }
        scanned += 2;
        uint16_t seg_len = read_be16(len_buf);
        if (seg_len < 2) {
            return;
        }
        bool is_sof = (marker >= 0xC0 && marker <= 0xC3) ||
                      (marker >= 0xC5 && marker <= 0xC7) ||
                      (marker >= 0xC9 && marker <= 0xCB) ||
                      (marker >= 0xCD && marker <= 0xCF);
        if (is_sof && seg_len >= 7) {
            uint8_t sof[5];
            if (fread(sof, 1, sizeof(sof), file) == sizeof(sof)) {
                *out_height = read_be16(sof + 1);
                *out_width = read_be16(sof + 3);
            }
            return;
        }
        if (fseek(file, (long)(seg_len - 2), SEEK_CUR) != 0) {
            return;
        }
        scanned += (size_t)(seg_len - 2);
    }
}

esp_err_t image_gen_probe_image_file(const char *path,
                                     char *out_mime,
                                     size_t out_mime_size,
                                     uint32_t *out_width,
                                     uint32_t *out_height)
{
    if (!path || !out_mime || out_mime_size == 0 || !out_width || !out_height) {
        return ESP_ERR_INVALID_ARG;
    }
    out_mime[0] = '\0';
    *out_width = 0;
    *out_height = 0;

    FILE *file = fopen(path, "rb");
    if (!file) {
        return ESP_FAIL;
    }
    uint8_t header[IMAGE_GEN_PROBE_HEADER_BYTES] = {0};
    size_t n = fread(header, 1, sizeof(header), file);

    static const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (n >= 24 && memcmp(header, png_sig, sizeof(png_sig)) == 0 && memcmp(header + 12, "IHDR", 4) == 0) {
        snprintf(out_mime, out_mime_size, "image/png");
        *out_width = read_be32(header + 16);
        *out_height = read_be32(header + 20);
        fclose(file);
        return ESP_OK;
    }
    if (n >= 3 && header[0] == 0xFF && header[1] == 0xD8 && header[2] == 0xFF) {
        snprintf(out_mime, out_mime_size, "image/jpeg");
        probe_jpeg_dimensions(file, out_width, out_height);
        fclose(file);
        return ESP_OK;
    }
    if (n >= 12 && memcmp(header, "RIFF", 4) == 0 && memcmp(header + 8, "WEBP", 4) == 0) {
        snprintf(out_mime, out_mime_size, "image/webp");
        if (n >= 30 && memcmp(header + 12, "VP8X", 4) == 0) {
            *out_width = read_le24(header + 24) + 1;
            *out_height = read_le24(header + 27) + 1;
        } else if (n >= 30 && memcmp(header + 12, "VP8 ", 4) == 0 &&
                   header[23] == 0x9D && header[24] == 0x01 && header[25] == 0x2A) {
            *out_width = (uint32_t)(read_le16(header + 26) & 0x3FFFU);
            *out_height = (uint32_t)(read_le16(header + 28) & 0x3FFFU);
        } else if (n >= 25 && memcmp(header + 12, "VP8L", 4) == 0 && header[20] == 0x2F) {
            uint32_t bits = (uint32_t)header[21] | ((uint32_t)header[22] << 8) |
                            ((uint32_t)header[23] << 16) | ((uint32_t)header[24] << 24);
            *out_width = (bits & 0x3FFFU) + 1;
            *out_height = ((bits >> 14) & 0x3FFFU) + 1;
        }
        fclose(file);
        return ESP_OK;
    }

    fclose(file);
    return ESP_ERR_INVALID_RESPONSE;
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
        image_gen_error_set(err, "no_memory", "Out of memory committing output file");
        return ESP_ERR_NO_MEM;
    }
    (void)unlink(backup);
    if (rename(output_path, backup) != 0) {
        free(backup);
        image_gen_error_set(err, "write_failed", "Failed to replace output file");
        return ESP_FAIL;
    }
    if (rename(temp_path, output_path) != 0) {
        (void)rename(backup, output_path);
        free(backup);
        image_gen_error_set(err, "write_failed", "Failed to commit generated image file");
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
        image_gen_error_set(err, "invalid_args", "Invalid image generation request");
        return ESP_ERR_INVALID_ARG;
    }

    if (claw_utils_file_make_parent_dirs(request->output_path) != ESP_OK) {
        image_gen_error_set(err, "write_failed", "Failed to prepare output directory");
        return ESP_FAIL;
    }

    char *temp_path = NULL;
    esp_err_t ret = make_temp_path(request->output_path, &temp_path);
    if (ret != ESP_OK) {
        image_gen_error_set(err, ret == ESP_ERR_NO_MEM ? "no_memory" : "write_failed",
                            "Failed to create temporary output path");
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
        image_gen_error_set(err, "unsupported", "Unsupported image generation backend");
        ret = ESP_ERR_NOT_SUPPORTED;
        break;
    }

    if (ret == ESP_OK && runtime->stop_requested && runtime->stop_requested(runtime->execution_ctx)) {
        image_gen_error_set(err, "cancelled", "Image generation cancelled");
        ret = ESP_ERR_INVALID_STATE;
    }

    if (ret == ESP_OK) {
        esp_err_t probe_err = image_gen_probe_image_file(temp_path,
                                                         out_result->mime_type,
                                                         sizeof(out_result->mime_type),
                                                         &out_result->width,
                                                         &out_result->height);
        if (probe_err != ESP_OK) {
            ESP_LOGW(TAG, "Generated file does not match known PNG/JPEG/WebP signature");
            snprintf(out_result->mime_type, sizeof(out_result->mime_type), "application/octet-stream");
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
