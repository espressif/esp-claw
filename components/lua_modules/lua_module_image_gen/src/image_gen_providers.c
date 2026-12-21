/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "image_gen_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define IMAGE_GEN_OPENAI_GENERATIONS_PATH        "/images/generations"
#define IMAGE_GEN_OPENAI_EDITS_PATH              "/images/edits"
#define IMAGE_GEN_DASHSCOPE_MULTIMODAL_PATH      "/services/aigc/multimodal-generation/generation"
#define IMAGE_GEN_DASHSCOPE_T2I_ASYNC_PATH       "/services/aigc/text2image/image-synthesis"
#define IMAGE_GEN_DASHSCOPE_I2I_ASYNC_PATH       "/services/aigc/image2image/image-synthesis"
#define IMAGE_GEN_DASHSCOPE_POLL_INITIAL_MS      500U
#define IMAGE_GEN_DASHSCOPE_POLL_STEADY_MS       1500U
#define IMAGE_GEN_DASHSCOPE_POLL_STEP_MS         50U

/* --- Shared helpers --- */

static const char *mime_from_image_path(const char *path, bool png_only)
{
    if (!path || !path[0]) {
        return NULL;
    }
    const char *ext = strrchr(path, '.');
    if (!ext) {
        return NULL;
    }
    if (strcasecmp(ext, ".png") == 0) {
        return "image/png";
    }
    if (png_only) {
        return NULL;
    }
    if (strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0) {
        return "image/jpeg";
    }
    if (strcasecmp(ext, ".webp") == 0) {
        return "image/webp";
    }
    return NULL;
}

static const char *safe_multipart_filename(const char *path, const char *mime)
{
    const char *slash = strrchr(path, '/');
    const char *base = (slash && slash[1]) ? slash + 1 : NULL;
    if (base) {
        bool safe = true;
        for (const char *p = base; *p; ++p) {
            unsigned char ch = (unsigned char) * p;
            if (ch < 0x20 || ch == '"' || ch == '\\' || ch == 0x7F) {
                safe = false;
                break;
            }
        }
        if (safe) {
            return base;
        }
    }
    if (strcmp(mime, "image/jpeg") == 0) {
        return "image.jpg";
    }
    if (strcmp(mime, "image/webp") == 0) {
        return "image.webp";
    }
    return "image.png";
}

static esp_err_t validate_input_file(const char *path,
                                     bool png_only,
                                     size_t max_bytes,
                                     image_gen_form_file_t *out_file,
                                     const char *field_name,
                                     image_gen_error_t *err)
{
    const char *mime = mime_from_image_path(path, png_only);
    if (!mime) {
        image_gen_error_set(err, "unsupported",
                            png_only ? "Mask image must be a .png file" :
                            "Input image must be a .jpg, .jpeg, .png, or .webp file");
        return ESP_ERR_NOT_SUPPORTED;
    }
    struct stat st = {0};
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        image_gen_error_set(err, "not_found", "Input image file not found: %s", path);
        return ESP_ERR_NOT_FOUND;
    }
    if (st.st_size <= 0) {
        image_gen_error_set(err, "invalid_args", "Input image file is empty");
        return ESP_ERR_INVALID_SIZE;
    }
    if ((uint64_t)st.st_size > (uint64_t)max_bytes) {
        image_gen_error_set(err, "too_large", "Input image exceeds %zu bytes limit", max_bytes);
        return ESP_ERR_INVALID_SIZE;
    }
    *out_file = (image_gen_form_file_t) {
        .field_name = field_name,
        .file_path = path,
        .filename = safe_multipart_filename(path, mime),
        .content_type = mime,
        .file_size = (size_t)st.st_size,
    };
    return ESP_OK;
}

static void make_placeholder_token(char *buf, size_t cap, const char *avoid)
{
    do {
        snprintf(buf, cap, "__CLAW_B64_%08x%08x__", (unsigned)esp_random(), (unsigned)esp_random());
    } while (avoid && strstr(avoid, buf) != NULL);
}

static esp_err_t split_json_around_token(cJSON *root,
                                         const char *token,
                                         char **out_prefix,
                                         char **out_suffix,
                                         image_gen_error_t *err)
{
    *out_prefix = NULL;
    *out_suffix = NULL;
    char *full = cJSON_PrintUnformatted(root);
    if (!full) {
        image_gen_error_set(err, "no_memory", "Out of memory serializing image request");
        return ESP_ERR_NO_MEM;
    }
    char *pos = strstr(full, token);
    if (!pos) {
        free(full);
        image_gen_error_set(err, "invalid_args", "Failed to prepare streamed base64 JSON request");
        return ESP_FAIL;
    }
    size_t prefix_len = (size_t)(pos - full);
    const char *tail = pos + strlen(token);
    size_t suffix_len = strlen(tail);

    char *prefix = malloc(prefix_len + 1);
    char *suffix = malloc(suffix_len + 1);
    if (!prefix || !suffix) {
        free(prefix);
        free(suffix);
        free(full);
        image_gen_error_set(err, "no_memory", "Out of memory preparing streamed image request");
        return ESP_ERR_NO_MEM;
    }
    memcpy(prefix, full, prefix_len);
    prefix[prefix_len] = '\0';
    memcpy(suffix, tail, suffix_len + 1);
    free(full);

    *out_prefix = prefix;
    *out_suffix = suffix;
    return ESP_OK;
}

static uint32_t remaining_budget_ms(int64_t deadline_us, const image_gen_runtime_t *runtime, uint32_t max_ms)
{
    if (runtime->stop_requested && runtime->stop_requested(runtime->execution_ctx)) {
        return 0;
    }
    int64_t left_us = deadline_us - esp_timer_get_time();
    if (left_us <= 0) {
        return 0;
    }
    uint32_t local_ms = (uint32_t)((left_us + 999) / 1000);
    if (local_ms > max_ms) {
        local_ms = max_ms;
    }
    if (runtime->remaining_ms) {
        uint32_t host_ms = runtime->remaining_ms(runtime->execution_ctx, local_ms);
        if (host_ms < local_ms) {
            local_ms = host_ms;
        }
    }
    return local_ms;
}

/* --- OpenAI Images backend --- */

static esp_err_t build_generations_json(const image_gen_runtime_t *runtime,
                                        const image_gen_request_t *request,
                                        char **out_json,
                                        image_gen_error_t *err)
{
    *out_json = NULL;
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        image_gen_error_set(err, "no_memory", "Out of memory building image request");
        return ESP_ERR_NO_MEM;
    }
    bool ok = cJSON_AddStringToObject(body, "model", runtime->model) != NULL &&
              cJSON_AddStringToObject(body, "prompt", request->prompt) != NULL &&
              cJSON_AddNumberToObject(body, "n", 1) != NULL;
    if (ok && request->size) {
        ok = cJSON_AddStringToObject(body, "size", request->size) != NULL;
    }
    if (ok && request->quality) {
        ok = cJSON_AddStringToObject(body, "quality", request->quality) != NULL;
    }
    if (ok && request->format) {
        ok = cJSON_AddStringToObject(body, "output_format", request->format) != NULL;
    }
    if (ok && request->response_format) {
        ok = cJSON_AddStringToObject(body, "response_format", request->response_format) != NULL;
    }
    if (ok && request->background) {
        ok = cJSON_AddStringToObject(body, "background", request->background) != NULL;
    }
    if (ok) {
        *out_json = cJSON_PrintUnformatted(body);
        ok = (*out_json != NULL);
    }
    cJSON_Delete(body);
    if (!ok) {
        image_gen_error_set(err, "no_memory", "Out of memory serializing image request");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t image_gen_openai_execute(const image_gen_runtime_t *runtime,
                                   const image_gen_request_t *request,
                                   const char *temp_output_path,
                                   image_gen_result_t *out_result,
                                   image_gen_error_t *err)
{
    bool is_edit = (request->image_path != NULL);
    uint32_t timeout_ms = request->timeout_ms ? request->timeout_ms : runtime->timeout_ms;
    size_t max_output_bytes = request->max_output_bytes ? request->max_output_bytes : runtime->max_output_bytes;

    char *url = image_gen_join_url(runtime->base_url,
                                   is_edit ? IMAGE_GEN_OPENAI_EDITS_PATH : IMAGE_GEN_OPENAI_GENERATIONS_PATH);
    if (!url) {
        image_gen_error_set(err, "no_memory", "Out of memory building endpoint URL");
        return ESP_ERR_NO_MEM;
    }

    char *json_body = NULL;
    image_gen_form_field_t fields[8];
    size_t field_count = 0;
    image_gen_form_file_t files[2];
    size_t file_count = 0;
    image_gen_http_post_result_t post_res = {0};
    cJSON *root = NULL;
    esp_err_t ret = ESP_OK;

    if (is_edit) {
        ret = validate_input_file(request->image_path, false, runtime->max_input_bytes,
                                  &files[file_count], "image", err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
        file_count++;
        if (request->mask_path) {
            ret = validate_input_file(request->mask_path, true, runtime->max_input_bytes,
                                      &files[file_count], "mask", err);
            if (ret != ESP_OK) {
                goto cleanup;
            }
            file_count++;
        }
        fields[field_count++] = (image_gen_form_field_t) {
            .name = "model", .value = runtime->model
        };
        fields[field_count++] = (image_gen_form_field_t) {
            .name = "prompt", .value = request->prompt
        };
        fields[field_count++] = (image_gen_form_field_t) {
            .name = "n", .value = "1"
        };
        if (request->size) {
            fields[field_count++] = (image_gen_form_field_t) {
                .name = "size", .value = request->size
            };
        }
        if (request->quality) {
            fields[field_count++] = (image_gen_form_field_t) {
                .name = "quality", .value = request->quality
            };
        }
        if (request->format) {
            fields[field_count++] = (image_gen_form_field_t) {
                .name = "output_format", .value = request->format
            };
        }
        if (request->response_format) {
            fields[field_count++] = (image_gen_form_field_t) {
                .name = "response_format", .value = request->response_format
            };
        }
        if (request->background) {
            fields[field_count++] = (image_gen_form_field_t) {
                .name = "background", .value = request->background
            };
        }
    } else {
        ret = build_generations_json(runtime, request, &json_body, err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
    }

    image_gen_http_post_t post_req = {
        .url = url,
        .api_key = runtime->api_key,
        .auth_type = runtime->auth_type,
        .json_body = json_body,
        .fields = is_edit ? fields : NULL,
        .field_count = field_count,
        .files = is_edit ? files : NULL,
        .file_count = file_count,
        .stream_b64_key = "b64_json",
        .temp_output_path = temp_output_path,
        .max_output_bytes = max_output_bytes,
        .timeout_ms = timeout_ms,
        .remaining_ms = runtime->remaining_ms,
        .stop_requested = runtime->stop_requested,
        .on_progress = runtime->on_progress,
        .execution_ctx = runtime->execution_ctx,
    };

    ret = image_gen_http_post(&post_req, &post_res, err);
    if (ret != ESP_OK) {
        goto cleanup;
    }

    root = cJSON_ParseWithOpts(post_res.meta_json ? post_res.meta_json : "", NULL, true);
    if (!root) {
        image_gen_error_set(err, "invalid_response", "Failed to parse OpenAI Images response JSON");
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *first = cJSON_IsArray(data) ? cJSON_GetArrayItem(data, 0) : NULL;
    if (!cJSON_IsObject(first)) {
        image_gen_error_set(err, "invalid_response", "OpenAI Images response contains no data entry");
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    cJSON *revised = cJSON_GetObjectItemCaseSensitive(first, "revised_prompt");
    if (cJSON_IsString(revised) && revised->valuestring && revised->valuestring[0]) {
        out_result->revised_prompt = strdup(revised->valuestring);
        if (!out_result->revised_prompt) {
            image_gen_error_set(err, "no_memory", "Out of memory copying revised_prompt");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }

    if (post_res.wrote_b64_file) {
        out_result->bytes = post_res.written_bytes;
        ret = ESP_OK;
        goto cleanup;
    }

    cJSON *download_url = cJSON_GetObjectItemCaseSensitive(first, "url");
    if (!cJSON_IsString(download_url) || !download_url->valuestring || !download_url->valuestring[0]) {
        image_gen_error_set(err, "invalid_response", "OpenAI Images response contains neither b64_json nor url");
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    image_gen_http_download_t dl_req = {
        .url = download_url->valuestring,
        .temp_output_path = temp_output_path,
        .max_output_bytes = max_output_bytes,
        .timeout_ms = timeout_ms,
        .remaining_ms = runtime->remaining_ms,
        .stop_requested = runtime->stop_requested,
        .on_progress = runtime->on_progress,
        .execution_ctx = runtime->execution_ctx,
    };
    size_t downloaded_bytes = 0;
    ret = image_gen_http_download(&dl_req, &downloaded_bytes, err);
    if (ret == ESP_OK) {
        out_result->bytes = downloaded_bytes;
    }

cleanup:
    cJSON_Delete(root);
    image_gen_http_post_result_clear(&post_res);
    free(json_body);
    free(url);
    return ret;
}

/* --- Google Gemini native generateContent backend --- */

static const char *map_dimensions_to_aspect_ratio(unsigned w, unsigned h)
{
    if (w == 0 || h == 0) {
        return NULL;
    }
    static const struct {
        unsigned rw;
        unsigned rh;
        const char *label;
    } ratios[] = {
        {1, 1, "1:1"},   {16, 9, "16:9"}, {9, 16, "9:16"}, {4, 3, "4:3"},
        {3, 4, "3:4"},   {3, 2, "3:2"},   {2, 3, "2:3"},   {4, 5, "4:5"},
        {5, 4, "5:4"},   {21, 9, "21:9"},
    };
    const char *best = "1:1";
    double target = (double)w / (double)h;
    double best_diff = 1e9;
    for (size_t i = 0; i < sizeof(ratios) / sizeof(ratios[0]); ++i) {
        double cand = (double)ratios[i].rw / (double)ratios[i].rh;
        double diff = target > cand ? target - cand : cand - target;
        if (diff < best_diff) {
            best_diff = diff;
            best = ratios[i].label;
        }
    }
    return best;
}

static bool add_gemini_image_config(cJSON *gen_cfg, const char *size)
{
    if (!size || !size[0]) {
        return true;
    }
    const char *aspect = NULL;
    const char *tier = NULL;
    if (strchr(size, ':') != NULL) {
        aspect = size;
    } else if (strcasecmp(size, "1K") == 0) {
        tier = "1K";
    } else if (strcasecmp(size, "2K") == 0) {
        tier = "2K";
    } else if (strcasecmp(size, "4K") == 0) {
        tier = "4K";
    } else {
        unsigned w = 0, h = 0;
        char sep = 0;
        if (sscanf(size, "%u%c%u", &w, &sep, &h) == 3 && (sep == 'x' || sep == 'X' || sep == '*')) {
            aspect = map_dimensions_to_aspect_ratio(w, h);
        }
    }
    if (!aspect && !tier) {
        return true;
    }
    cJSON *img_cfg = cJSON_AddObjectToObject(gen_cfg, "imageConfig");
    if (!img_cfg) {
        return false;
    }
    if (aspect && !cJSON_AddStringToObject(img_cfg, "aspectRatio", aspect)) {
        return false;
    }
    if (tier && !cJSON_AddStringToObject(img_cfg, "imageSize", tier)) {
        return false;
    }
    return true;
}

esp_err_t image_gen_gemini_execute(const image_gen_runtime_t *runtime,
                                   const image_gen_request_t *request,
                                   const char *temp_output_path,
                                   image_gen_result_t *out_result,
                                   image_gen_error_t *err)
{
    if (request->mask_path) {
        image_gen_error_set(err, "unsupported", "Gemini backend does not support separate mask images");
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint32_t timeout_ms = request->timeout_ms ? request->timeout_ms : runtime->timeout_ms;
    size_t max_output_bytes = request->max_output_bytes ? request->max_output_bytes : runtime->max_output_bytes;

    char *endpoint = image_gen_format("/models/%s:generateContent", runtime->model);
    char *url = endpoint ? image_gen_join_url(runtime->base_url, endpoint) : NULL;
    free(endpoint);
    if (!url) {
        image_gen_error_set(err, "no_memory", "Out of memory building Gemini endpoint URL");
        return ESP_ERR_NO_MEM;
    }

    image_gen_form_file_t input_file = {0};
    char token[40] = {0};
    cJSON *req_root = NULL;
    char *json_body = NULL;
    char *json_prefix = NULL;
    char *json_suffix = NULL;
    image_gen_http_post_result_t post_res = {0};
    cJSON *resp_root = NULL;
    esp_err_t ret = ESP_OK;

    if (request->image_path) {
        ret = validate_input_file(request->image_path, false, runtime->max_input_bytes, &input_file, "image", err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
        make_placeholder_token(token, sizeof(token), request->prompt);
    }

    req_root = cJSON_CreateObject();
    cJSON *contents = req_root ? cJSON_AddArrayToObject(req_root, "contents") : NULL;
    cJSON *msg = contents ? cJSON_CreateObject() : NULL;
    cJSON *parts = msg ? cJSON_AddArrayToObject(msg, "parts") : NULL;
    if (!parts) {
        cJSON_Delete(msg);
        image_gen_error_set(err, "no_memory", "Out of memory building Gemini request");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    cJSON_AddItemToArray(contents, msg);

    if (request->image_path) {
        cJSON *img_part = cJSON_CreateObject();
        cJSON *inline_data = img_part ? cJSON_AddObjectToObject(img_part, "inlineData") : NULL;
        if (!inline_data ||
                !cJSON_AddStringToObject(inline_data, "mimeType", input_file.content_type) ||
                !cJSON_AddStringToObject(inline_data, "data", token)) {
            cJSON_Delete(img_part);
            image_gen_error_set(err, "no_memory", "Out of memory adding Gemini inlineData part");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        cJSON_AddItemToArray(parts, img_part);
    }

    cJSON *text_part = cJSON_CreateObject();
    if (!text_part || !cJSON_AddStringToObject(text_part, "text", request->prompt)) {
        cJSON_Delete(text_part);
        image_gen_error_set(err, "no_memory", "Out of memory adding Gemini prompt part");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    cJSON_AddItemToArray(parts, text_part);

    cJSON *gen_cfg = cJSON_AddObjectToObject(req_root, "generationConfig");
    cJSON *modalities = gen_cfg ? cJSON_AddArrayToObject(gen_cfg, "responseModalities") : NULL;
    if (!modalities ||
            !cJSON_AddItemToArray(modalities, cJSON_CreateString("TEXT")) ||
            !cJSON_AddItemToArray(modalities, cJSON_CreateString("IMAGE")) ||
            !add_gemini_image_config(gen_cfg, request->size)) {
        image_gen_error_set(err, "no_memory", "Out of memory adding Gemini generationConfig");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    if (request->image_path) {
        ret = split_json_around_token(req_root, token, &json_prefix, &json_suffix, err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
    } else {
        json_body = cJSON_PrintUnformatted(req_root);
        if (!json_body) {
            image_gen_error_set(err, "no_memory", "Out of memory serializing Gemini request");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }

    image_gen_http_post_t post_req = {
        .url = url,
        .api_key = runtime->api_key,
        .auth_type = runtime->auth_type,
        .api_key_header_name = "x-goog-api-key",
        .json_body = json_body,
        .json_prefix = json_prefix,
        .json_file_path = request->image_path ? input_file.file_path : NULL,
        .json_file_size = input_file.file_size,
        .json_suffix = json_suffix,
        .stream_b64_key = "data",
        .stream_b64_require_inline_data = true,
        .temp_output_path = temp_output_path,
        .max_output_bytes = max_output_bytes,
        .timeout_ms = timeout_ms,
        .remaining_ms = runtime->remaining_ms,
        .stop_requested = runtime->stop_requested,
        .on_progress = runtime->on_progress,
        .execution_ctx = runtime->execution_ctx,
    };

    ret = image_gen_http_post(&post_req, &post_res, err);
    if (ret != ESP_OK) {
        goto cleanup;
    }

    resp_root = cJSON_ParseWithOpts(post_res.meta_json ? post_res.meta_json : "", NULL, true);
    if (!resp_root) {
        image_gen_error_set(err, "invalid_response", "Failed to parse Gemini response JSON");
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    cJSON *candidates = cJSON_GetObjectItemCaseSensitive(resp_root, "candidates");
    cJSON *first = cJSON_IsArray(candidates) ? cJSON_GetArrayItem(candidates, 0) : NULL;
    cJSON *content = cJSON_IsObject(first) ? cJSON_GetObjectItemCaseSensitive(first, "content") : NULL;
    cJSON *resp_parts = cJSON_IsObject(content) ? cJSON_GetObjectItemCaseSensitive(content, "parts") : NULL;
    const char *text_note = NULL;
    if (cJSON_IsArray(resp_parts)) {
        cJSON *part = NULL;
        cJSON_ArrayForEach(part, resp_parts) {
            cJSON *txt = cJSON_GetObjectItemCaseSensitive(part, "text");
            if (cJSON_IsString(txt) && txt->valuestring && txt->valuestring[0]) {
                text_note = txt->valuestring;
                break;
            }
        }
    }

    if (!post_res.wrote_b64_file) {
        cJSON *finish = cJSON_IsObject(first) ? cJSON_GetObjectItemCaseSensitive(first, "finishReason") : NULL;
        cJSON *feedback = cJSON_GetObjectItemCaseSensitive(resp_root, "promptFeedback");
        cJSON *block = cJSON_IsObject(feedback) ? cJSON_GetObjectItemCaseSensitive(feedback, "blockReason") : NULL;
        if (cJSON_IsString(block) && block->valuestring && block->valuestring[0]) {
            image_gen_error_set(err, "provider_error", "Gemini blocked request: %s", block->valuestring);
        } else if (cJSON_IsString(finish) && finish->valuestring && finish->valuestring[0] &&
                   strcmp(finish->valuestring, "STOP") != 0) {
            image_gen_error_set(err, "provider_error", "Gemini returned no image (finishReason: %s)",
                                finish->valuestring);
        } else if (text_note) {
            image_gen_error_set(err, "invalid_response", "Gemini returned text instead of an image: %.160s", text_note);
        } else {
            image_gen_error_set(err, "invalid_response", "Gemini response contains no inline image data");
        }
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    if (text_note) {
        out_result->revised_prompt = strdup(text_note);
        if (!out_result->revised_prompt) {
            image_gen_error_set(err, "no_memory", "Out of memory copying Gemini text note");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }
    out_result->bytes = post_res.written_bytes;
    ret = ESP_OK;

cleanup:
    cJSON_Delete(resp_root);
    image_gen_http_post_result_clear(&post_res);
    free(json_body);
    free(json_prefix);
    free(json_suffix);
    cJSON_Delete(req_root);
    free(url);
    return ret;
}

/* --- Alibaba Cloud DashScope (Tongyi Wanxiang) backend --- */

static bool dashscope_uses_async_endpoint(const char *model)
{
    if (!model) {
        return false;
    }
    return strncasecmp(model, "wanx", 4) == 0 ||
           strncasecmp(model, "wan2.1", 6) == 0 ||
           strncasecmp(model, "wan2.2", 6) == 0 ||
           strncasecmp(model, "wan2.5", 6) == 0;
}

static void normalize_dashscope_size(const char *size, char *out, size_t out_cap)
{
    if (!size || !out || out_cap == 0) {
        return;
    }
    size_t len = strlen(size);
    if (len >= out_cap) {
        len = out_cap - 1;
    }
    memcpy(out, size, len);
    out[len] = '\0';
    unsigned w = 0, h = 0;
    char sep = 0;
    if (sscanf(out, "%u%c%u", &w, &sep, &h) == 3 && (sep == 'x' || sep == 'X')) {
        snprintf(out, out_cap, "%u*%u", w, h);
    }
}

static char *normalize_dashscope_base_url(const char *base_url)
{
    if (!base_url) {
        return NULL;
    }
    size_t len = strlen(base_url);
    while (len > 0 && base_url[len - 1] == '/') {
        len--;
    }
    static const char suffix[] = "/compatible-mode/v1";
    const size_t suffix_len = sizeof(suffix) - 1;
    if (len >= suffix_len && strncasecmp(base_url + len - suffix_len, suffix, suffix_len) == 0) {
        size_t prefix_len = len - suffix_len;
        return image_gen_format("%.*s/api/v1", (int)prefix_len, base_url);
    }
    return strdup(base_url);
}

static bool task_id_is_safe(const char *id)
{
    if (!id || !id[0]) {
        return false;
    }
    for (const char *p = id; *p; ++p) {
        unsigned char c = (unsigned char) * p;
        if (!isalnum(c) && c != '-' && c != '_') {
            return false;
        }
    }
    return true;
}

static const char *extract_dashscope_image_url(const cJSON *output, const char **out_actual_prompt)
{
    if (out_actual_prompt) {
        *out_actual_prompt = NULL;
    }
    if (!cJSON_IsObject(output)) {
        return NULL;
    }

    /* New multimodal-generation response: output.choices[0].message.content[].image */
    cJSON *choices = cJSON_GetObjectItemCaseSensitive(output, "choices");
    cJSON *choice0 = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
    cJSON *message = cJSON_IsObject(choice0) ? cJSON_GetObjectItemCaseSensitive(choice0, "message") : NULL;
    cJSON *content = cJSON_IsObject(message) ? cJSON_GetObjectItemCaseSensitive(message, "content") : NULL;
    if (cJSON_IsArray(content)) {
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, content) {
            cJSON *img = cJSON_GetObjectItemCaseSensitive(item, "image");
            if (cJSON_IsString(img) && img->valuestring && img->valuestring[0]) {
                return img->valuestring;
            }
        }
    }

    /* Async image-synthesis response: output.results[0].url */
    cJSON *results = cJSON_GetObjectItemCaseSensitive(output, "results");
    cJSON *res0 = cJSON_IsArray(results) ? cJSON_GetArrayItem(results, 0) : NULL;
    if (cJSON_IsObject(res0)) {
        if (out_actual_prompt) {
            cJSON *actual = cJSON_GetObjectItemCaseSensitive(res0, "actual_prompt");
            if (cJSON_IsString(actual) && actual->valuestring && actual->valuestring[0]) {
                *out_actual_prompt = actual->valuestring;
            }
        }
        cJSON *url = cJSON_GetObjectItemCaseSensitive(res0, "url");
        if (cJSON_IsString(url) && url->valuestring && url->valuestring[0]) {
            return url->valuestring;
        }
    }
    return NULL;
}

static esp_err_t poll_sleep_ms(uint32_t ms, int64_t deadline_us, const image_gen_runtime_t *runtime,
                               image_gen_error_t *err)
{
    uint32_t elapsed = 0;
    while (elapsed < ms) {
        if (runtime->stop_requested && runtime->stop_requested(runtime->execution_ctx)) {
            image_gen_error_set(err, "cancelled", "Image generation cancelled");
            return ESP_ERR_INVALID_STATE;
        }
        uint32_t budget = remaining_budget_ms(deadline_us, runtime, ms - elapsed);
        if (!budget) {
            image_gen_error_set(err, "timeout", "DashScope task polling deadline exceeded");
            return ESP_ERR_TIMEOUT;
        }
        uint32_t step = budget < IMAGE_GEN_DASHSCOPE_POLL_STEP_MS ? budget : IMAGE_GEN_DASHSCOPE_POLL_STEP_MS;
        vTaskDelay(pdMS_TO_TICKS(step));
        elapsed += step;
    }
    return ESP_OK;
}

esp_err_t image_gen_dashscope_execute(const image_gen_runtime_t *runtime,
                                      const image_gen_request_t *request,
                                      const char *temp_output_path,
                                      image_gen_result_t *out_result,
                                      image_gen_error_t *err)
{
    if (request->mask_path) {
        image_gen_error_set(err, "unsupported", "DashScope backend does not support separate mask images");
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint32_t timeout_ms = request->timeout_ms ? request->timeout_ms : runtime->timeout_ms;
    size_t max_output_bytes = request->max_output_bytes ? request->max_output_bytes : runtime->max_output_bytes;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;

    bool async_mode = dashscope_uses_async_endpoint(runtime->model);
    const char *path = IMAGE_GEN_DASHSCOPE_MULTIMODAL_PATH;
    if (async_mode) {
        path = request->image_path ? IMAGE_GEN_DASHSCOPE_I2I_ASYNC_PATH : IMAGE_GEN_DASHSCOPE_T2I_ASYNC_PATH;
    }
    char *base_url = normalize_dashscope_base_url(runtime->base_url);
    char *url = base_url ? image_gen_join_url(base_url, path) : NULL;
    if (!url) {
        free(base_url);
        image_gen_error_set(err, "no_memory", "Out of memory building DashScope endpoint URL");
        return ESP_ERR_NO_MEM;
    }

    image_gen_form_file_t input_file = {0};
    char token[40] = {0};
    char data_uri[96] = {0};
    cJSON *req_root = NULL;
    char *json_body = NULL;
    char *json_prefix = NULL;
    char *json_suffix = NULL;
    image_gen_http_post_result_t post_res = {0};
    cJSON *resp_root = NULL;
    char *poll_url = NULL;
    char *poll_json = NULL;
    cJSON *poll_root = NULL;
    char *download_url = NULL;
    esp_err_t ret = ESP_OK;

    if (request->image_path) {
        ret = validate_input_file(request->image_path, false, runtime->max_input_bytes, &input_file, "image", err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
        make_placeholder_token(token, sizeof(token), request->prompt);
        snprintf(data_uri, sizeof(data_uri), "data:%s;base64,%s", input_file.content_type, token);
    }

    req_root = cJSON_CreateObject();
    cJSON *input = req_root ? cJSON_AddObjectToObject(req_root, "input") : NULL;
    cJSON *params = req_root ? cJSON_AddObjectToObject(req_root, "parameters") : NULL;
    if (!input || !params || !cJSON_AddStringToObject(req_root, "model", runtime->model) ||
            !cJSON_AddNumberToObject(params, "n", 1)) {
        image_gen_error_set(err, "no_memory", "Out of memory building DashScope request");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    if (request->size) {
        char norm_size[IMAGE_GEN_MAX_OPTION_BYTES + 1] = {0};
        normalize_dashscope_size(request->size, norm_size, sizeof(norm_size));
        if (!cJSON_AddStringToObject(params, "size", norm_size)) {
            image_gen_error_set(err, "no_memory", "Out of memory adding DashScope size");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }

    if (async_mode) {
        if (!cJSON_AddStringToObject(input, "prompt", request->prompt)) {
            image_gen_error_set(err, "no_memory", "Out of memory adding DashScope prompt");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        if (request->image_path) {
            cJSON *images = cJSON_AddArrayToObject(input, "images");
            if (!images || !cJSON_AddItemToArray(images, cJSON_CreateString(data_uri))) {
                image_gen_error_set(err, "no_memory", "Out of memory adding DashScope input image");
                ret = ESP_ERR_NO_MEM;
                goto cleanup;
            }
        }
    } else {
        cJSON *messages = cJSON_AddArrayToObject(input, "messages");
        cJSON *msg = messages ? cJSON_CreateObject() : NULL;
        cJSON *content = msg ? cJSON_AddArrayToObject(msg, "content") : NULL;
        if (!content || !cJSON_AddStringToObject(msg, "role", "user")) {
            cJSON_Delete(msg);
            image_gen_error_set(err, "no_memory", "Out of memory adding DashScope message");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        cJSON_AddItemToArray(messages, msg);
        if (request->image_path) {
            cJSON *img_item = cJSON_CreateObject();
            if (!img_item || !cJSON_AddStringToObject(img_item, "image", data_uri)) {
                cJSON_Delete(img_item);
                image_gen_error_set(err, "no_memory", "Out of memory adding DashScope image item");
                ret = ESP_ERR_NO_MEM;
                goto cleanup;
            }
            cJSON_AddItemToArray(content, img_item);
        }
        cJSON *text_item = cJSON_CreateObject();
        if (!text_item || !cJSON_AddStringToObject(text_item, "text", request->prompt)) {
            cJSON_Delete(text_item);
            image_gen_error_set(err, "no_memory", "Out of memory adding DashScope text item");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
        cJSON_AddItemToArray(content, text_item);
    }

    if (request->image_path) {
        ret = split_json_around_token(req_root, token, &json_prefix, &json_suffix, err);
        if (ret != ESP_OK) {
            goto cleanup;
        }
    } else {
        json_body = cJSON_PrintUnformatted(req_root);
        if (!json_body) {
            image_gen_error_set(err, "no_memory", "Out of memory serializing DashScope request");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }

    static const image_gen_http_header_t async_headers[] = {
        {.name = "X-DashScope-Async", .value = "enable"},
    };
    image_gen_http_post_t post_req = {
        .url = url,
        .api_key = runtime->api_key,
        .auth_type = runtime->auth_type,
        .extra_headers = async_mode ? async_headers : NULL,
        .extra_header_count = async_mode ? 1 : 0,
        .json_body = json_body,
        .json_prefix = json_prefix,
        .json_file_path = request->image_path ? input_file.file_path : NULL,
        .json_file_size = input_file.file_size,
        .json_suffix = json_suffix,
        .timeout_ms = remaining_budget_ms(deadline_us, runtime, timeout_ms),
        .remaining_ms = runtime->remaining_ms,
        .stop_requested = runtime->stop_requested,
        .execution_ctx = runtime->execution_ctx,
    };

    ret = image_gen_http_post(&post_req, &post_res, err);
    if (ret != ESP_OK) {
        goto cleanup;
    }

    resp_root = cJSON_ParseWithOpts(post_res.meta_json ? post_res.meta_json : "", NULL, true);
    if (!resp_root) {
        image_gen_error_set(err, "invalid_response", "Failed to parse DashScope response JSON");
        ret = ESP_ERR_INVALID_RESPONSE;
        goto cleanup;
    }

    cJSON *output = cJSON_GetObjectItemCaseSensitive(resp_root, "output");
    const char *actual_prompt = NULL;
    const char *img_url = extract_dashscope_image_url(output, &actual_prompt);

    if (!img_url) {
        cJSON *task_id = cJSON_IsObject(output) ? cJSON_GetObjectItemCaseSensitive(output, "task_id") : NULL;
        if (!cJSON_IsString(task_id) || !task_id_is_safe(task_id->valuestring)) {
            image_gen_error_set(err, "invalid_response", "DashScope response contains neither image URL nor task_id");
            ret = ESP_ERR_INVALID_RESPONSE;
            goto cleanup;
        }
        char *task_path = image_gen_format("/tasks/%s", task_id->valuestring);
        poll_url = task_path ? image_gen_join_url(base_url, task_path) : NULL;
        free(task_path);
        if (!poll_url) {
            image_gen_error_set(err, "no_memory", "Out of memory building DashScope task poll URL");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }

        for (unsigned attempt = 0;; ++attempt) {
            uint32_t delay_ms = (attempt < 2) ? IMAGE_GEN_DASHSCOPE_POLL_INITIAL_MS : IMAGE_GEN_DASHSCOPE_POLL_STEADY_MS;
            ret = poll_sleep_ms(delay_ms, deadline_us, runtime, err);
            if (ret != ESP_OK) {
                goto cleanup;
            }

            free(poll_json);
            poll_json = NULL;
            cJSON_Delete(poll_root);
            poll_root = NULL;

            image_gen_http_get_json_t poll_req = {
                .url = poll_url,
                .api_key = runtime->api_key,
                .auth_type = runtime->auth_type,
                .timeout_ms = remaining_budget_ms(deadline_us, runtime, timeout_ms),
                .remaining_ms = runtime->remaining_ms,
                .stop_requested = runtime->stop_requested,
                .execution_ctx = runtime->execution_ctx,
            };
            int poll_status = 0;
            ret = image_gen_http_get_json(&poll_req, &poll_json, &poll_status, err);
            if (ret != ESP_OK) {
                goto cleanup;
            }

            poll_root = cJSON_ParseWithOpts(poll_json, NULL, true);
            if (!poll_root) {
                image_gen_error_set(err, "invalid_response", "Failed to parse DashScope task status JSON");
                ret = ESP_ERR_INVALID_RESPONSE;
                goto cleanup;
            }
            cJSON *poll_out = cJSON_GetObjectItemCaseSensitive(poll_root, "output");
            cJSON *st = cJSON_IsObject(poll_out) ? cJSON_GetObjectItemCaseSensitive(poll_out, "task_status") : NULL;
            const char *status_str = (cJSON_IsString(st) && st->valuestring) ? st->valuestring : "";

            if (strcmp(status_str, "PENDING") == 0 || strcmp(status_str, "RUNNING") == 0 ||
                    strcmp(status_str, "QUEUED") == 0) {
                continue;
            }
            if (strcmp(status_str, "SUCCEEDED") == 0) {
                img_url = extract_dashscope_image_url(poll_out, &actual_prompt);
                if (!img_url) {
                    image_gen_error_set(err, "invalid_response", "DashScope succeeded without image URL");
                    ret = ESP_ERR_INVALID_RESPONSE;
                    goto cleanup;
                }
                break;
            }
            cJSON *msg = cJSON_IsObject(poll_out) ? cJSON_GetObjectItemCaseSensitive(poll_out, "message") : NULL;
            cJSON *code = cJSON_IsObject(poll_out) ? cJSON_GetObjectItemCaseSensitive(poll_out, "code") : NULL;
            if (cJSON_IsString(msg) && msg->valuestring && msg->valuestring[0]) {
                image_gen_error_set(err, "provider_error", "DashScope task %s: %s",
                                    status_str[0] ? status_str : "FAILED", msg->valuestring);
            } else if (cJSON_IsString(code) && code->valuestring && code->valuestring[0]) {
                image_gen_error_set(err, "provider_error", "DashScope task %s: %s",
                                    status_str[0] ? status_str : "FAILED", code->valuestring);
            } else {
                image_gen_error_set(err, "provider_error", "DashScope task ended with status %s",
                                    status_str[0] ? status_str : "UNKNOWN");
            }
            ret = ESP_FAIL;
            goto cleanup;
        }
    }

    if (actual_prompt && actual_prompt[0]) {
        out_result->revised_prompt = strdup(actual_prompt);
        if (!out_result->revised_prompt) {
            image_gen_error_set(err, "no_memory", "Out of memory copying DashScope actual_prompt");
            ret = ESP_ERR_NO_MEM;
            goto cleanup;
        }
    }

    download_url = strdup(img_url);
    if (!download_url) {
        image_gen_error_set(err, "no_memory", "Out of memory copying DashScope image URL");
        ret = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    uint32_t dl_budget = remaining_budget_ms(deadline_us, runtime, timeout_ms);
    if (!dl_budget) {
        if (runtime->stop_requested && runtime->stop_requested(runtime->execution_ctx)) {
            image_gen_error_set(err, "cancelled", "Image generation cancelled");
            ret = ESP_ERR_INVALID_STATE;
        } else {
            image_gen_error_set(err, "timeout", "Image download deadline exceeded");
            ret = ESP_ERR_TIMEOUT;
        }
        goto cleanup;
    }

    image_gen_http_download_t dl_req = {
        .url = download_url,
        .temp_output_path = temp_output_path,
        .max_output_bytes = max_output_bytes,
        .timeout_ms = dl_budget,
        .remaining_ms = runtime->remaining_ms,
        .stop_requested = runtime->stop_requested,
        .on_progress = runtime->on_progress,
        .execution_ctx = runtime->execution_ctx,
    };
    size_t downloaded_bytes = 0;
    ret = image_gen_http_download(&dl_req, &downloaded_bytes, err);
    if (ret == ESP_OK) {
        out_result->bytes = downloaded_bytes;
    }

cleanup:
    free(download_url);
    cJSON_Delete(poll_root);
    free(poll_json);
    free(poll_url);
    cJSON_Delete(resp_root);
    image_gen_http_post_result_clear(&post_res);
    free(json_body);
    free(json_prefix);
    free(json_suffix);
    cJSON_Delete(req_root);
    free(url);
    free(base_url);
    return ret;
}
