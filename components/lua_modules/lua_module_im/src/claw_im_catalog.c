/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_catalog.h"
#include "claw_paths.h"
#include "claw_utils_file.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CATALOG_MAX_ITEMS 512
#define CATALOG_MAX_BYTES (256 * 1024)
// JSON numbers must remain exact before conversion to native integers.
#define CATALOG_MAX_ACTIVITY_ORDER UINT64_C(9007199254740991)
#define HISTORY_MAX_BYTES (1024 * 1024)
#define NOTICE_MAX_ITEMS 32
#define NOTICE_TEXT_MAX 8192
#define NOTICE_FILE_MAX_BYTES (512 * 1024)
#define NOTICE_DIR "webim_notices"

static const claw_execution_context_t s_agent_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "im-catalog"};

struct claw_im_catalog_t {
    agent_host_handle_t agent;
    claw_im_catalog_publish_fn publish_input;
    void *publish_ctx;
    SemaphoreHandle_t lock;
    cJSON *items;
    uint64_t activity;
    bool dirty;
    char path[256];
    void (*changed)(void *);
    void *changed_ctx;
    void (*notice)(const claw_im_catalog_notice_t *, void *);
    void *notice_ctx;
};

static const char *str(const cJSON *item, const char *key)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, key));
    return value ? value : "";
}

static esp_err_t save_locked(claw_im_catalog_handle_t handle)
{
    handle->dirty = true;
    char *text = cJSON_PrintUnformatted(handle->items);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_utils_file_write_atomic(handle->path, text, strlen(text));
    free(text);
    if (err == ESP_OK) {
        handle->dirty = false;
    }
    return err;
}

/* Call after releasing the catalog lock; notification may enqueue HTTP work. */
void claw_im_catalog_notify(claw_im_catalog_handle_t handle)
{
    if (!handle || !handle->lock) {
        return;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    void (*callback)(void *) = handle->changed;
    void *ctx = handle->changed_ctx;
    xSemaphoreGive(handle->lock);
    if (callback) {
        callback(ctx);
    }
}

static void notify_notice(claw_im_catalog_handle_t handle, const claw_im_catalog_notice_t *notice)
{
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    void (*callback)(const claw_im_catalog_notice_t *, void *) = handle->notice;
    void *ctx = handle->notice_ctx;
    xSemaphoreGive(handle->lock);
    if (callback) {
        callback(notice, ctx);
    }
}

/* Returns ESP_ERR_INVALID_RESPONSE or ESP_ERR_INVALID_SIZE only for unusable file content. */
static esp_err_t load_items(claw_im_catalog_handle_t handle)
{
    FILE *file = fopen(handle->path, "rb");
    if (!file) {
        if (errno != ENOENT) {
            return ESP_FAIL;
        }
        handle->items = cJSON_CreateArray();
        return handle->items ? ESP_OK : ESP_ERR_NO_MEM;
    }
    esp_err_t err = fseek(file, 0, SEEK_END) == 0 ? ESP_OK : ESP_FAIL;
    long size = ftell(file);
    if (err == ESP_OK && (size < 0 || size > CATALOG_MAX_BYTES)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    char *text = err == ESP_OK ? calloc(1, (size_t)size + 1) : NULL;
    if (err == ESP_OK && !text) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && (fseek(file, 0, SEEK_SET) != 0 || fread(text, 1, size, file) != size)) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && !memchr(text, 0, (size_t)size)) {
        handle->items = cJSON_ParseWithLengthOpts(text, (size_t)size + 1, NULL, true);
    }
    free(text);
    fclose(file);
    if (err != ESP_OK) {
        return err;
    }
    if (!cJSON_IsArray(handle->items) || cJSON_GetArraySize(handle->items) > CATALOG_MAX_ITEMS) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    cJSON *item;
    cJSON_ArrayForEach(item, handle->items) {
        double id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "session_id"));
        double activity = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "activity_order"));
        if (strlen(str(item, "session")) != 32 || !isfinite(id) || id < 1 || id > UINT32_MAX || floor(id) != id ||
                !isfinite(activity) || activity < 0 || activity > CATALOG_MAX_ACTIVITY_ORDER || floor(activity) != activity) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        if (activity > handle->activity) {
            handle->activity = activity;
        }
    }
    return ESP_OK;
}

/* The catalog is only an index; set an unusable file aside so the runtime still starts. */
static esp_err_t quarantine_items(claw_im_catalog_handle_t handle)
{
    esp_err_t err = claw_utils_file_quarantine(handle->path);
    if (err != ESP_OK) {
        return err;
    }
    cJSON_Delete(handle->items);
    handle->activity = 0;
    handle->items = cJSON_CreateArray();
    return handle->items ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_im_catalog_create(const claw_im_catalog_config_t *config, claw_im_catalog_handle_t *ret_handle)
{
    if (!config || !config->agent || !config->path || !ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    claw_im_catalog_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    if (strlcpy(handle->path, config->path, sizeof(handle->path)) >= sizeof(handle->path)) {
        free(handle); return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = ESP_OK;
    handle->agent = config->agent;
    handle->publish_input = config->publish_input;
    handle->publish_ctx = config->publish_ctx;
    handle->lock = xSemaphoreCreateMutex();
    if (!handle || !handle->lock) {
        free(handle);
        return ESP_ERR_NO_MEM;
    }
    err = claw_utils_file_restore_backup(handle->path);
    if (err == ESP_OK) {
        err = load_items(handle);
    }
    if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_SIZE) {
        err = quarantine_items(handle);
    }
    if (err != ESP_OK) {
        cJSON_Delete(handle->items);
        handle->items = NULL;
        vSemaphoreDelete(handle->lock);
        free(handle);
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}
static cJSON *find_locked(claw_im_catalog_handle_t handle, const char *id, uint32_t session_id)
{
    cJSON *item;
    cJSON_ArrayForEach(item, handle->items) {
        if (id ? strcmp(str(item, "session"), id) == 0 : cJSON_GetNumberValue(cJSON_GetObjectItem(item, "session_id")) == session_id) {
            return item;
        }
    }
    return NULL;
}

static void copy_info(const cJSON *item, claw_im_session_info_t *out)
{
    memset(out, 0, sizeof(*out));
    strlcpy(out->id, str(item, "session"), sizeof(out->id));
    out->session_id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "session_id"));
    strlcpy(out->channel, str(item, "source"), sizeof(out->channel));
    strlcpy(out->chat_id, str(item, "chat_id"), sizeof(out->chat_id));
    strlcpy(out->title, str(item, "title"), sizeof(out->title));
    strlcpy(out->alias, str(item, "alias"), sizeof(out->alias));
    strlcpy(out->delivery_state, str(item, "delivery_state"), sizeof(out->delivery_state));
    out->activity = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "activity_order"));
}

esp_err_t claw_im_catalog_note(claw_im_catalog_handle_t handle, uint32_t session_id, const char *channel, const char *chat_id, const char *text)
{
    if (!session_id || !channel || !chat_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle || !handle->items) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    if (handle->activity >= CATALOG_MAX_ACTIVITY_ORDER) {
        xSemaphoreGive(handle->lock);
        return ESP_ERR_INVALID_SIZE;
    }
    cJSON *item = find_locked(handle, NULL, session_id);
    esp_err_t err = ESP_OK;
    if (!item) {
        if (cJSON_GetArraySize(handle->items) >= CATALOG_MAX_ITEMS) {
            err = ESP_ERR_NO_MEM;
        } else {
            char id[CLAW_SESSION_PUBLIC_ID_SIZE], alias[16];
            snprintf(id, sizeof(id), "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32,
                     esp_random(), esp_random(), esp_random(), esp_random());
            snprintf(alias, sizeof(alias), "%" PRIu32, session_id);
            item = cJSON_CreateObject();
            if (!item || !cJSON_AddStringToObject(item, "session", id) ||
                    !cJSON_AddNumberToObject(item, "session_id", session_id) ||
                    !cJSON_AddStringToObject(item, "source", channel) ||
                    !cJSON_AddStringToObject(item, "chat_id", chat_id) ||
                    !cJSON_AddStringToObject(item, "alias", alias) ||
                    !cJSON_AddStringToObject(item, "title", "") ||
                    !cJSON_AddStringToObject(item, "delivery_state", "") ||
                    !cJSON_AddNumberToObject(item, "activity_order", 0) ||
                    !cJSON_AddNullToObject(item, "updated_at") || !cJSON_AddItemToArray(handle->items, item)) {
                cJSON_Delete(item); item = NULL; err = ESP_ERR_NO_MEM;
            }
        }
    }
    if (err == ESP_OK) {
        if (!str(item, "title")[0] && text && text[0]) {
            char title[CLAW_SESSION_TITLE_SIZE];
            size_t n = strnlen(text, sizeof(title) - 1);
            while (n && ((unsigned char)text[n] & 0xc0) == 0x80) {
                n--;
            }
            memcpy(title, text, n); title[n] = 0;
            if (!cJSON_ReplaceItemInObject(item, "title", cJSON_CreateString(title))) {
                err = ESP_ERR_NO_MEM;
            }
        }
        cJSON_SetNumberValue(cJSON_GetObjectItem(item, "activity_order"), ++handle->activity);
        time_t now = time(NULL);
        if (now > 1700000000 && !cJSON_ReplaceItemInObject(item, "updated_at", cJSON_CreateNumber((double)now * 1000))) {
            err = ESP_ERR_NO_MEM;
        }
        if (err == ESP_OK) {
            err = save_locked(handle);
        }
    }
    xSemaphoreGive(handle->lock);
    if (err == ESP_OK) {
        claw_im_catalog_notify(handle);
    }
    return err;
}

esp_err_t claw_im_catalog_get(claw_im_catalog_handle_t handle, const char *id, claw_im_session_info_t *out)
{
    if (!id || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle || !handle->items) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    esp_err_t err = handle->dirty ? save_locked(handle) : ESP_OK;
    cJSON *item = find_locked(handle, id, 0);
    if (err == ESP_OK && item) {
        copy_info(item, out);
    }
    xSemaphoreGive(handle->lock);
    return err != ESP_OK ? err : item ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static int compare_activity(const void *a, const void *b)
{
    const cJSON *left = *(cJSON * const *)a, *right = *(cJSON * const *)b;
    double l = cJSON_GetNumberValue(cJSON_GetObjectItem(left, "activity_order"));
    double r = cJSON_GetNumberValue(cJSON_GetObjectItem(right, "activity_order"));
    return l != r ? (l > r ? -1 : 1) : strcmp(str(left, "session"), str(right, "session"));
}

esp_err_t claw_im_catalog_list(claw_im_catalog_handle_t handle, const char *channel, size_t offset, size_t limit, cJSON **out)
{
    if (!out || !limit || limit > 50) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle || !handle->items) {
        return ESP_ERR_INVALID_STATE;
    }
    *out = NULL;
    size_t count = 0;
    esp_err_t err = agent_host_session_list(handle->agent, &s_agent_context, NULL, 0, &count);
    if (err != ESP_OK && err != ESP_ERR_INVALID_SIZE) {
        return err;
    }
    if (count > CATALOG_MAX_ITEMS) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint32_t *ids = calloc(count ? count : 1, sizeof(*ids));
    if (!ids) {
        return ESP_ERR_NO_MEM;
    }
    err = agent_host_session_list(handle->agent, &s_agent_context, ids, count, &count);
    if (err != ESP_OK) {
        free(ids);
        return err;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    if (handle->dirty) {
        err = save_locked(handle);
    }
    size_t used = 0;
    cJSON **sorted = calloc(CATALOG_MAX_ITEMS, sizeof(*sorted));
    cJSON *response = cJSON_CreateObject(), *items = response ? cJSON_AddArrayToObject(response, "items") : NULL;
    if (!sorted || !items) {
        err = ESP_ERR_NO_MEM;
    }
    cJSON *item;
    if (err == ESP_OK) {
        cJSON_ArrayForEach(item, handle->items) {
            uint32_t id = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "session_id"));
            bool live = false;
            for (size_t i = 0; i < count; i++) {
                if (ids[i] == id) {
                    live = true;
                }
            }
            if (live && (!channel || !channel[0] || strcmp(channel, "all") == 0 || strcmp(channel, str(item, "source")) == 0)) {
                sorted[used++] = item;
            }
        }
    }
    if (err == ESP_OK) {
        qsort(sorted, used, sizeof(*sorted), compare_activity);
        for (size_t i = offset; i < used && i - offset < limit; i++) {
            item = cJSON_Duplicate(sorted[i], true);
            if (!item || !cJSON_AddItemToArray(items, item)) {
                cJSON_Delete(item);
                err = ESP_ERR_NO_MEM;
                break;
            }
            cJSON_DeleteItemFromObject(item, "session_id");
        }
        if (!cJSON_AddBoolToObject(response, "has_more", offset + limit < used) ||
                !cJSON_AddNumberToObject(response, "next_cursor", offset + cJSON_GetArraySize(items))) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        *out = response;
        response = NULL;
    }
    cJSON_Delete(response); free(sorted); free(ids);
    xSemaphoreGive(handle->lock);
    return err;
}

esp_err_t claw_im_catalog_create_session(claw_im_catalog_handle_t handle, claw_im_session_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t id = 0;
    esp_err_t err = agent_host_session_create(handle->agent, &s_agent_context, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &id);
    if (err != ESP_OK) {
        return err;
    }
    err = claw_im_catalog_note(handle, id, "web", "web-ui", NULL);
    if (err != ESP_OK) {
        agent_host_session_delete(handle->agent, &s_agent_context, id);
        return err;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    copy_info(find_locked(handle, NULL, id), out);
    xSemaphoreGive(handle->lock);
    return ESP_OK;
}

esp_err_t claw_im_catalog_rename(claw_im_catalog_handle_t handle, const char *id, const char *title)
{
    if (!id || !title || !title[0] || strlen(title) >= CLAW_SESSION_TITLE_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle || !handle->items) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON *item = find_locked(handle, id, 0);
    esp_err_t err = item ? ESP_OK : ESP_ERR_NOT_FOUND;
    if (err == ESP_OK && !cJSON_ReplaceItemInObject(item, "title", cJSON_CreateString(title))) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = save_locked(handle);
    }
    xSemaphoreGive(handle->lock);
    if (err == ESP_OK) {
        claw_im_catalog_notify(handle);
    }
    return err;
}

static esp_err_t notice_path(const claw_im_catalog_handle_t handle, const char *public_id, char **out);

esp_err_t claw_im_catalog_delete_session(claw_im_catalog_handle_t handle, const char *id)
{
    claw_im_session_info_t *info = calloc(1, sizeof(*info));
    if (!info) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_im_catalog_get(handle, id, info);
    char *notice = NULL;
    if (err == ESP_OK) {
        err = notice_path(handle, info->id, &notice);
    }
    if (err == ESP_OK) {
        err = agent_host_session_delete(handle->agent, &s_agent_context, info->session_id);
    }
    free(info);
    if (err != ESP_OK) {
        free(notice);
        return err;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON *item = find_locked(handle, id, 0);
    if (item) {
        cJSON_Delete(cJSON_DetachItemViaPointer(handle->items, item));
    }
    err = save_locked(handle);
    if (err == ESP_OK) {
        remove(notice);
    }
    xSemaphoreGive(handle->lock);
    if (err == ESP_OK) {
        claw_im_catalog_notify(handle);
    }
    free(notice);
    return err;
}

void claw_im_catalog_set_change_callback(claw_im_catalog_handle_t handle, void (*callback)(void *), void *ctx)
{
    if (!handle || !handle->lock) {
        return;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    handle->changed = callback;
    handle->changed_ctx = ctx;
    xSemaphoreGive(handle->lock);
}

void claw_im_catalog_set_notice_callback(claw_im_catalog_handle_t handle,
                                         void (*callback)(const claw_im_catalog_notice_t *, void *), void *ctx)
{
    if (!handle || !handle->lock) {
        return;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    handle->notice = callback;
    handle->notice_ctx = ctx;
    xSemaphoreGive(handle->lock);
}

esp_err_t claw_im_catalog_set_delivery(claw_im_catalog_handle_t handle, uint32_t id, const char *state)
{
    if (!handle || !state || !handle->items) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON *item = find_locked(handle, NULL, id);
    esp_err_t err = ESP_OK;
    if (item) {
        if (!cJSON_ReplaceItemInObject(item, "delivery_state", cJSON_CreateString(state))) {
            err = ESP_ERR_NO_MEM;
        }
        if (err == ESP_OK) {
            err = save_locked(handle);
        }
    }
    xSemaphoreGive(handle->lock);
    if (err == ESP_OK) {
        claw_im_catalog_notify(handle);
    }
    return err;
}

static bool whole_number(double value, double maximum)
{
    return isfinite(value) && value >= 0 && value <= maximum && floor(value) == value;
}

static esp_err_t notice_path(const claw_im_catalog_handle_t handle, const char *public_id, char **out)
{
    *out = NULL;
    if (!public_id || strlen(public_id) != CLAW_SESSION_PUBLIC_ID_SIZE - 1) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *slash = strrchr(handle->path, '/');
    size_t dir_len = slash ? (size_t)(slash - handle->path) : 0;
    int length = snprintf(NULL, 0, "%.*s%s%s/%s.json", (int)dir_len, slash ? handle->path : "", slash ? "/" : "",
                          NOTICE_DIR, public_id);
    if (length < 0) {
        return ESP_FAIL;
    }
    char *path = malloc((size_t)length + 1);
    if (!path) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(path, (size_t)length + 1, "%.*s%s%s/%s.json", (int)dir_len, slash ? handle->path : "", slash ? "/" : "",
             NOTICE_DIR, public_id);
    *out = path;
    return ESP_OK;
}

static cJSON *notice_document(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root || !cJSON_AddNumberToObject(root, "next_id", 1) || !cJSON_AddArrayToObject(root, "items")) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static bool notice_document_ok(const cJSON *root)
{
    double next = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(root, "next_id"));
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsObject(root) || !whole_number(next, CATALOG_MAX_ACTIVITY_ORDER) || next < 1 || !cJSON_IsArray(items) ||
            cJSON_GetArraySize(items) > NOTICE_MAX_ITEMS) {
        return false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, items) {
        double id = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(item, "id"));
        const cJSON *text = cJSON_GetObjectItemCaseSensitive(item, "text");
        double after = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(item, "after"));
        if (!cJSON_IsObject(item) || !whole_number(id, CATALOG_MAX_ACTIVITY_ORDER) || id < 1 || !cJSON_IsString(text) ||
                !text->valuestring || strlen(text->valuestring) > NOTICE_TEXT_MAX ||
                !whole_number(after, CATALOG_MAX_ACTIVITY_ORDER)) {
            return false;
        }
    }
    return true;
}

static esp_err_t load_notices(const char *path, cJSON **out)
{
    *out = NULL;
    esp_err_t err = claw_utils_file_restore_backup(path);
    if (err != ESP_OK) {
        return err;
    }
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (errno != ENOENT) {
            return ESP_FAIL;
        }
        *out = notice_document();
        return *out ? ESP_OK : ESP_ERR_NO_MEM;
    }
    err = fseek(file, 0, SEEK_END) == 0 ? ESP_OK : ESP_FAIL;
    long size = ftell(file);
    if (err == ESP_OK && (size < 0 || size > NOTICE_FILE_MAX_BYTES)) {
        err = ESP_ERR_INVALID_SIZE;
    }
    char *text = err == ESP_OK ? calloc(1, (size_t)size + 1) : NULL;
    if (err == ESP_OK && !text) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && (fseek(file, 0, SEEK_SET) != 0 || (size > 0 && fread(text, 1, (size_t)size, file) != (size_t)size))) {
        err = ESP_FAIL;
    }
    fclose(file);
    if (err == ESP_OK) {
        *out = cJSON_ParseWithLengthOpts(text, (size_t)size + 1, NULL, true);
        if (!*out || !notice_document_ok(*out)) {
            cJSON_Delete(*out);
            *out = NULL;
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    free(text);
    return err;
}

static esp_err_t save_notices(const char *path, const cJSON *doc)
{
    esp_err_t err = claw_utils_file_make_parent_dirs(path);
    char *text = err == ESP_OK ? cJSON_PrintUnformatted(doc) : NULL;
    if (err == ESP_OK && !text) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = claw_utils_file_write_atomic(path, text, strlen(text));
    }
    free(text);
    return err;
}

static esp_err_t append_notice(cJSON *doc, const char *text, double after, double *id)
{
    cJSON *items = cJSON_GetObjectItemCaseSensitive(doc, "items");
    double next = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(doc, "next_id"));
    if (!items || !whole_number(next, CATALOG_MAX_ACTIVITY_ORDER - 1) || next < 1) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    while (cJSON_GetArraySize(items) >= NOTICE_MAX_ITEMS) {
        cJSON_DeleteItemFromArray(items, 0);
    }
    cJSON *item = cJSON_CreateObject();
    if (!item || !cJSON_AddNumberToObject(item, "id", next) || !cJSON_AddStringToObject(item, "text", text) ||
            !cJSON_AddNumberToObject(item, "after", after) || !cJSON_AddItemToArray(items, item)) {
        cJSON_Delete(item);
        return ESP_ERR_NO_MEM;
    }
    cJSON_SetNumberValue(cJSON_GetObjectItemCaseSensitive(doc, "next_id"), next + 1);
    if (id) {
        *id = next;
    }
    return ESP_OK;
}

static esp_err_t read_agent_history(uint32_t id, size_t before, size_t limit, cJSON **out)
{
    *out = NULL;
    size_t size = 8192;
    esp_err_t err;
    do {
        char *text = malloc(size);
        if (!text) {
            return ESP_ERR_NO_MEM;
        }
        err = claw_agent_session_read_history(id, before, limit, text, size);
        if (err == ESP_OK) {
            *out = cJSON_Parse(text);
            if (!*out) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
        }
        free(text);
        if (err != ESP_ERR_INVALID_SIZE) {
            return err;
        }
        size *= 2;
    } while (size <= HISTORY_MAX_BYTES);
    return ESP_ERR_INVALID_SIZE;
}

static bool same_assistant(const cJSON *history, const char *text)
{
    const cJSON *messages = cJSON_GetObjectItemCaseSensitive(history, "messages");
    if (!cJSON_IsArray(messages) || cJSON_GetArraySize(messages) == 0) {
        return false;
    }
    const cJSON *last = cJSON_GetArrayItem(messages, cJSON_GetArraySize(messages) - 1);
    const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(last, "role"));
    const char *body = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(last, "text"));
    return role && body && strcmp(role, "assistant") == 0 && strcmp(body, text) == 0;
}

static esp_err_t attach_notices(claw_im_catalog_handle_t handle, uint32_t session_id, cJSON *history)
{
    cJSON_DeleteItemFromObject(history, "notices");
    cJSON *notices = cJSON_AddArrayToObject(history, "notices");
    if (!notices) {
        return ESP_ERR_NO_MEM;
    }
    if (!handle || !handle->items || !handle->lock) {
        return ESP_OK;
    }
    char *path = NULL;
    cJSON *doc = NULL;
    // Loading may restore a backup, so it must not interleave with a delivery replacing the file.
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON *item = find_locked(handle, NULL, session_id);
    esp_err_t err = item ? notice_path(handle, str(item, "session"), &path) : ESP_OK;
    if (err == ESP_OK && path) {
        err = load_notices(path, &doc);
    }
    xSemaphoreGive(handle->lock);
    if (!path) {
        return err;
    }
    free(path);
    if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_SIZE || err == ESP_FAIL) {
        cJSON_Delete(doc);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        cJSON_Delete(doc);
        return err;
    }
    const cJSON *stored;
    cJSON_ArrayForEach(stored, cJSON_GetObjectItemCaseSensitive(doc, "items")) {
        cJSON *copy = cJSON_CreateObject();
        if (!copy || !cJSON_AddNumberToObject(copy, "id", cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(stored, "id"))) ||
                !cJSON_AddStringToObject(copy, "text", str(stored, "text")) ||
                !cJSON_AddNumberToObject(copy, "after", cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(stored, "after"))) ||
                !cJSON_AddItemToArray(notices, copy)) {
            cJSON_Delete(copy);
            cJSON_Delete(doc);
            return ESP_ERR_NO_MEM;
        }
    }
    cJSON_Delete(doc);
    return ESP_OK;
}

static esp_err_t select_web_session(claw_im_catalog_handle_t handle, const char *channel, const char *chat_id,
                                    char *public_id, uint32_t *session_id)
{
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON *best = NULL;
    double best_activity = -1;
    cJSON *item;
    cJSON_ArrayForEach(item, handle->items) {
        if ((*session_id && cJSON_GetNumberValue(cJSON_GetObjectItem(item, "session_id")) != *session_id) ||
                strcmp(str(item, "source"), channel) != 0 || strcmp(str(item, "chat_id"), chat_id) != 0) {
            continue;
        }
        double activity = cJSON_GetNumberValue(cJSON_GetObjectItem(item, "activity_order"));
        if (!best || activity > best_activity) {
            best = item;
            best_activity = activity;
        }
    }
    if (best) {
        strlcpy(public_id, str(best, "session"), CLAW_SESSION_PUBLIC_ID_SIZE);
        *session_id = cJSON_GetNumberValue(cJSON_GetObjectItem(best, "session_id"));
    }
    xSemaphoreGive(handle->lock);
    return best ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t claw_im_catalog_read_history(claw_im_catalog_handle_t handle, uint32_t id, size_t before, size_t limit, cJSON **out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    cJSON *history = NULL;
    esp_err_t err = read_agent_history(id, before, limit, &history);
    if (err != ESP_OK) {
        return err;
    }
    err = attach_notices(handle, id, history);
    if (err != ESP_OK) {
        cJSON_Delete(history);
        return err;
    }
    *out = history;
    return ESP_OK;
}

esp_err_t claw_im_catalog_deliver(claw_im_catalog_handle_t handle, const claw_im_gateway_message_t *message)
{
    if (!handle || !message || !message->channel || strcmp(message->channel, "web") || !message->chat_id ||
            !message->chat_id[0] || !message->message || !message->message[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle->items || !handle->lock) {
        return ESP_ERR_INVALID_STATE;
    }
    char public_id[CLAW_SESSION_PUBLIC_ID_SIZE];
    const char *text = message->message;
    uint32_t session_id = message->session_id;
    esp_err_t err = select_web_session(handle, message->channel, message->chat_id, public_id, &session_id);
    if (err != ESP_OK) {
        return err;
    }
    cJSON *history = NULL;
    err = read_agent_history(session_id, 0, 1, &history);
    if (err != ESP_OK) {
        return err;
    }
    bool echo = message->agent_output && same_assistant(history, text);
    double after = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(history, "total"));
    cJSON_Delete(history);
    if (!whole_number(after, CATALOG_MAX_ACTIVITY_ORDER)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (echo) {
        claw_im_catalog_notify(handle);
        return ESP_OK;
    }
    if (strlen(text) > NOTICE_TEXT_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    char *path = NULL;
    err = notice_path(handle, public_id, &path);
    if (err != ESP_OK) {
        return err;
    }
    double notice_id = 0;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON *doc = NULL;
    err = load_notices(path, &doc);
    if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_SIZE) {
        cJSON_Delete(doc);
        doc = notice_document();
        err = doc ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        err = append_notice(doc, text, after, &notice_id);
    }
    if (err == ESP_OK) {
        err = save_notices(path, doc);
    }
    cJSON_Delete(doc);
    xSemaphoreGive(handle->lock);
    free(path);
    if (err == ESP_OK) {
        claw_im_catalog_notice_t notice = {.id = notice_id, .after = after, .text = text};
        strlcpy(notice.session, public_id, sizeof(notice.session));
        notify_notice(handle, &notice);
    }
    return err;
}

esp_err_t claw_im_catalog_submit(claw_im_catalog_handle_t handle, const claw_im_session_info_t *info, const char *text, const char *message_id,
                                 const char *sender_id, uint32_t request_id)
{
    if (!handle || !info || !text || !message_id || !info->session_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle->publish_input) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    claw_event_t *event = calloc(1, sizeof(*event));
    if (!event) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_ERR_INVALID_SIZE;
    if (!info->channel[0] || !info->chat_id[0] || strlen(info->channel) >= sizeof(event->source_channel) ||
            strlen(info->chat_id) >= sizeof(event->chat_id) || strlen(message_id) >= sizeof(event->message_id) ||
            strlen(text) > CLAW_EVENT_MAX_TEXT_BYTES) {
        goto done;
    }
    // A prompt reply must not open a new turn or update the conversation preview.
    event->request_id = request_id;
    if (!request_id) {
        const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_SERVICE, .principal = "im-catalog",
                                              .channel = info->channel, .chat_id = info->chat_id, .correlation_id = message_id
                                             };
        err = agent_host_session_open(handle->agent, &ctx, info->session_id);
        if (err != ESP_OK) {
            goto done;
        }
        err = claw_im_catalog_note(handle, info->session_id, info->channel, info->chat_id, text);
        if (err != ESP_OK) {
            goto done;
        }
    }
    if (sender_id && strlcpy(event->sender_id, sender_id, sizeof(event->sender_id)) >= sizeof(event->sender_id)) {
        err = ESP_ERR_INVALID_SIZE;
        goto done;
    }
    strcpy(event->source, "web");
    strcpy(event->event_type, "message");
    strcpy(event->content_type, "text");
    strcpy(event->source_channel, info->channel);
    strcpy(event->chat_id, info->chat_id);
    strcpy(event->message_id, message_id);
    strcpy(event->correlation_id, message_id);
    snprintf(event->event_id, sizeof(event->event_id), "web-%08" PRIx32 "-%08" PRIx32, esp_random(), esp_random());
    event->session_id = info->session_id;
    event->session_policy = CLAW_SESSION_POLICY_CHAT;
    event->text = (char *)text;
    err = handle->publish_input(event, handle->publish_ctx);
done:
    free(event);
    return err;
}

esp_err_t claw_im_catalog_delete(claw_im_catalog_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    esp_err_t err = handle->dirty ? save_locked(handle) : ESP_OK;
    xSemaphoreGive(handle->lock);
    if (err != ESP_OK) {
        return err;
    }
    cJSON_Delete(handle->items);
    if (handle->lock) {
        vSemaphoreDelete(handle->lock);
    }
    free(handle);
    return ESP_OK;
}
