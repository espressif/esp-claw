/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_skill.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

/* Keep the Rust adapter's read-only ABI while catalog ownership and locking
 * stay in claw_skill. The iterator holds the registry lock for each snapshot. */
static esp_err_t append_catalog(const claw_skill_catalog_entry_t *entry, void *ctx)
{
    cJSON *item = cJSON_CreateObject();
    cJSON *groups = cJSON_CreateStringArray(entry->cap_groups, entry->cap_group_count);
    if (!item || !groups) {
        cJSON_Delete(item);
        cJSON_Delete(groups);
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddItemToObject(item, "cap_groups", groups)) {
        cJSON_Delete(groups);
        cJSON_Delete(item);
        return ESP_ERR_NO_MEM;
    }
    if (!cJSON_AddStringToObject(item, "id", entry->id) ||
        !cJSON_AddStringToObject(item, "file", entry->file) ||
        !cJSON_AddStringToObject(item, "summary", entry->summary) ||
        !cJSON_AddStringToObject(item, "manage_mode",
            entry->manage_mode == CLAW_SKILL_MANAGE_MODE_RUNTIME ? "runtime" : "readonly") ||
        !cJSON_AddItemToArray(ctx, item)) {
        cJSON_Delete(item);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t claw_skill_render_catalog_json(char *buf, size_t size)
{
    if (!buf || !size) return ESP_ERR_INVALID_ARG;
    cJSON *root = cJSON_CreateObject();
    cJSON *skills = root ? cJSON_AddArrayToObject(root, "skills") : NULL;
    if (!skills) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_skill_foreach_catalog_entry(append_catalog, skills);
    if (err == ESP_OK && !cJSON_PrintPreallocated(root, buf, size, false)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    cJSON_Delete(root);
    return err;
}

typedef struct {
    char *buf;
    size_t size;
    size_t used;
} skill_list_t;

static esp_err_t append_list(const claw_skill_catalog_entry_t *entry, void *ctx)
{
    skill_list_t *list = ctx;
    int n = snprintf(list->buf + list->used, list->size - list->used,
                     "- %s: %s\n", entry->id, entry->summary);
    if (n < 0 || (size_t)n >= list->size - list->used) return ESP_ERR_INVALID_SIZE;
    list->used += n;
    return ESP_OK;
}

esp_err_t claw_skill_read_skills_list(char *buf, size_t size)
{
    if (!buf || !size) return ESP_ERR_INVALID_ARG;
    int n = snprintf(buf, size, "Available skills:\n");
    if (n < 0 || (size_t)n >= size) return ESP_ERR_INVALID_SIZE;
    skill_list_t list = {buf, size, n};
    return claw_skill_foreach_catalog_entry(append_list, &list);
}
