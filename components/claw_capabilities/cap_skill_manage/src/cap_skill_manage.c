/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "claw_skill.h"
#include "cap_skill_manage.h"
#include "claw_cap.h"
#include "esp_log.h"

static const char *TAG = "cap_skill_manage";

#define CAP_SKILL_STRINGIFY_INNER(value) #value
#define CAP_SKILL_STRINGIFY(value) CAP_SKILL_STRINGIFY_INNER(value)
#define CAP_SKILL_ID_SCHEMA \
    "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{" \
    "\"skill_id\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":" CAP_SKILL_STRINGIFY(CLAW_SKILL_ID_MAX_LEN) "," \
    "\"pattern\":\"^[A-Za-z0-9_-]+$\"}},\"required\":[\"skill_id\"]}"

static void cap_skill_write_error(char *output, size_t output_size, const char *code, const char *message, const char *skill_id)
{
    if (!output || output_size == 0) {
        return;
    }
    if (skill_id && skill_id[0]) {
        snprintf(output, output_size, "{\"ok\":false,\"code\":\"%s\",\"error\":\"%s\",\"skill_id\":\"%s\"}", code, message, skill_id);
    } else {
        snprintf(output, output_size, "{\"ok\":false,\"code\":\"%s\",\"error\":\"%s\"}", code, message);
    }
}

static esp_err_t cap_skill_parse_id(const char *input_json, char skill_id[CLAW_SKILL_ID_MAX_LEN + 1], char *output, size_t output_size)
{
    cJSON *root = cJSON_ParseWithOpts(input_json ? input_json : "{}", NULL, true);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        cap_skill_write_error(output, output_size, "invalid_input", "input must be a JSON object", NULL);
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *field = NULL;
    cJSON_ArrayForEach(field, root) {
        if (!field->string || strcmp(field->string, "skill_id") != 0) {
            cJSON_Delete(root);
            cap_skill_write_error(output, output_size, "invalid_input", "unknown input field", NULL);
            return ESP_ERR_INVALID_ARG;
        }
    }
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "skill_id");
    if (!cJSON_IsString(item) || !claw_skill_id_is_valid(item->valuestring)) {
        cJSON_Delete(root);
        cap_skill_write_error(output, output_size, "invalid_skill_id", "skill_id must match ^[A-Za-z0-9_-]{1,63}$", NULL);
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(skill_id, CLAW_SKILL_ID_MAX_LEN + 1, "%s", item->valuestring);
    cJSON_Delete(root);
    return ESP_OK;
}

static esp_err_t cap_skill_write_success(const char *skill_id, char *output, size_t output_size)
{
    int written;

    if (!output || output_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    written = snprintf(output, output_size, "{\"ok\":true,\"skill_id\":\"%s\"}", skill_id);
    return written >= 0 && (size_t)written < output_size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t cap_skill_publish_execute(const char *input_json, const claw_cap_call_context_t *ctx, char *output, size_t output_size)
{
    char skill_id[CLAW_SKILL_ID_MAX_LEN + 1] = {0};
    esp_err_t err;

    (void)ctx;
    err = cap_skill_parse_id(input_json, skill_id, output, output_size);
    if (err != ESP_OK) {
        return err;
    }
    err = cap_skill_write_success(skill_id, output, output_size);
    if (err != ESP_OK) return err;
    err = claw_skill_publish(skill_id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "publish %s failed: %s", skill_id, esp_err_to_name(err));
        cap_skill_write_error(output, output_size, err == ESP_ERR_NOT_FOUND ? "skill_not_found" :
                            err == ESP_ERR_INVALID_ARG ? "invalid_skill" : err == ESP_ERR_TIMEOUT ? "busy" : "publish_failed",
                            "failed to publish runtime skill", skill_id);
        return err;
    }
    return ESP_OK;
}

static esp_err_t cap_skill_remove_execute(const char *input_json, const claw_cap_call_context_t *ctx, char *output, size_t output_size)
{
    char skill_id[CLAW_SKILL_ID_MAX_LEN + 1] = {0};
    esp_err_t err;

    (void)ctx;
    err = cap_skill_parse_id(input_json, skill_id, output, output_size);
    if (err != ESP_OK) {
        return err;
    }
    err = cap_skill_write_success(skill_id, output, output_size);
    if (err != ESP_OK) return err;
    err = claw_skill_remove(skill_id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "remove %s failed: %s", skill_id, esp_err_to_name(err));
        cap_skill_write_error(output, output_size, err == ESP_ERR_NOT_FOUND ? "skill_not_found" :
                            err == ESP_ERR_INVALID_STATE ? "readonly_skill" : err == ESP_ERR_TIMEOUT ? "busy" : "remove_failed",
                            "failed to remove runtime skill", skill_id);
        return err;
    }
    return ESP_OK;
}

static const claw_cap_descriptor_t s_skill_manage_descriptors[] = {
    {
        .id = "publish_skill",
        .name = "publish_skill",
        .family = "skill",
        .description = "Validate and publish an existing runtime Skill after its files have been created or updated. Call skill_reload afterwards to refresh the Rust catalog.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = CAP_SKILL_ID_SCHEMA,
        .execute = cap_skill_publish_execute,
    },
    {
        .id = "remove_skill",
        .name = "remove_skill",
        .family = "skill",
        .description = "Recursively remove a runtime Skill directory from writable storage and refresh the C Skill registry. Call skill_reload afterwards to refresh the Rust catalog.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = CAP_SKILL_ID_SCHEMA,
        .execute = cap_skill_remove_execute,
    },
};

static const claw_cap_group_t s_skill_manage_group = {
    .group_id = "cap_skill_manage",
    .descriptors = s_skill_manage_descriptors,
    .descriptor_count = sizeof(s_skill_manage_descriptors) / sizeof(s_skill_manage_descriptors[0]),
};

esp_err_t cap_skill_manage_register_group(void)
{
    if (claw_cap_group_exists(s_skill_manage_group.group_id)) {
        return ESP_OK;
    }
    esp_err_t err = claw_cap_register_group(&s_skill_manage_group);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register %s failed: %s", s_skill_manage_group.group_id, esp_err_to_name(err));
    }
    return err;
}
