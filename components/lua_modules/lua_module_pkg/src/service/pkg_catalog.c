/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_utils_file.h"
#include "esp_check.h"
#include "esp_rom_crc.h"

#define PKG_KEY_QUERY      "query"
#define PKG_KEY_ITEMS      "items"
#define PKG_KEY_STATE      "state"
#define PKG_KEY_DESC       "description"
#define PKG_KEY_DESC_I18N  "description_i18n"
#define PKG_KEY_SIZE       "size"
#define PKG_KEY_UPDATE     "update"
#define PKG_KEY_SOURCE     "source"
#define PKG_SOURCE_STORE   "store"
#define PKG_SOURCE_LOCAL   "local"
#define PKG_CACHE_KEY_SIZE 16

static const char *TAG = "claw_pkg";

// Catalog item fields kept in the cache, as {server key, cache key}.
static const char *const s_item_fields[][2] = {
    {"runtime_id", PKG_KEY_ID},
    {"project_id", PKG_KEY_PROJECT_ID},
    {"version_id", PKG_KEY_VERSION_ID},
    {"version", PKG_KEY_VERSION},
    {"display_name", "name"},
    {"description", PKG_KEY_DESC},
    {"description_i18n", PKG_KEY_DESC_I18N},
    {"category", "category"},
    {"tags", "tags"},
    {"peripherals", "peripherals"},
    {"featured", "featured"},
    {"icon_url", "icon_url"},
    {"bundle_size", PKG_KEY_SIZE},
    {"published_at", "published_at"},
};

static uint32_t text_key(const char *text)
{
    return esp_rom_crc32_le(0, (const uint8_t *)text, strlen(text));
}

static esp_err_t catalog_path(claw_pkg_handle_t pkg, const char *query, char *path, size_t size)
{
    char name[PKG_CACHE_KEY_SIZE];
    snprintf(name, sizeof(name), "%08x.json", (unsigned)text_key(query));
    return pkg_store_path(pkg, true, PKG_CATALOG_DIR, name, path, size);
}

// Bounds a cache directory while keeping the file at path, whose name follows the last '/'.
static void evict_around(claw_pkg_handle_t pkg, const char *subdir, size_t max_files, const char *path)
{
    char directory[PKG_PATH_SIZE];
    if (pkg_store_path(pkg, true, subdir, NULL, directory, sizeof(directory)) == ESP_OK) {
        pkg_cache_evict(directory, max_files, strrchr(path, '/') + 1);
    }
}

static bool set_string(cJSON *object, const char *key, const char *value)
{
    cJSON *item = value ? cJSON_CreateString(value) : cJSON_CreateNull();
    if (!item) {
        return false;
    }
    if (cJSON_HasObjectItem(object, key)) {
        return cJSON_ReplaceItemInObjectCaseSensitive(object, key, item);
    }
    return cJSON_AddItemToObject(object, key, item);
}

// Records the newest published version on a receipt; returns true when it changed.
static bool note_latest(cJSON *receipt, const char *version_id, const char *version)
{
    const char *known = pkg_json_string(receipt, PKG_KEY_LATEST_ID);
    if ((known && version_id && !strcmp(known, version_id)) || (!known && !version_id &&
                                                                cJSON_HasObjectItem(receipt, PKG_KEY_LATEST_ID))) {
        return false;
    }
    return set_string(receipt, PKG_KEY_LATEST_ID, version_id) && set_string(receipt, PKG_KEY_LATEST, version);
}

/* --- Refresh --- */

static cJSON *compact_item(const cJSON *source)
{
    if (!claw_pkg_id_is_valid(pkg_json_string(source, "runtime_id")) || !pkg_json_string(source, "version_id")) {
        return NULL;
    }
    cJSON *item = cJSON_CreateObject();
    for (size_t i = 0; item && i < sizeof(s_item_fields) / sizeof(s_item_fields[0]); ++i) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(source, s_item_fields[i][0]);
        cJSON *copy = value ? cJSON_Duplicate(value, true) : NULL;
        if (value && (!copy || !cJSON_AddItemToObject(item, s_item_fields[i][1], copy))) {
            cJSON_Delete(copy);
            cJSON_Delete(item);
            item = NULL;
        }
    }
    const cJSON *owner = cJSON_GetObjectItemCaseSensitive(source, "owner");
    const char *author = pkg_json_string(owner, "handle");
    if (item && author && !cJSON_AddStringToObject(item, "author", author)) {
        cJSON_Delete(item);
        item = NULL;
    }
    return item;
}

static cJSON *compact_page(const char *query, const cJSON *root)
{
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(root, PKG_KEY_ITEMS);
    if (!cJSON_IsArray(items)) {
        return NULL;
    }
    cJSON *page = cJSON_CreateObject();
    cJSON *list = page ? cJSON_AddArrayToObject(page, PKG_KEY_ITEMS) : NULL;
    bool ok = list && cJSON_AddStringToObject(page, PKG_KEY_QUERY, query);
    static const char *const numbers[] = {"page", "page_size", "total"};
    for (size_t i = 0; ok && i < sizeof(numbers) / sizeof(numbers[0]); ++i) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(root, numbers[i]);
        ok = cJSON_AddNumberToObject(page, numbers[i], cJSON_IsNumber(value) ? value->valuedouble : 0) != NULL;
    }
    ok = ok && cJSON_AddBoolToObject(page, "has_more",
                                     cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "has_more")));
    const cJSON *source;
    cJSON_ArrayForEach(source, items) {
        cJSON *item = ok ? compact_item(source) : NULL;
        if (item) {
            cJSON_AddItemToArray(list, item);
        }
    }
    if (!ok) {
        cJSON_Delete(page);
        return NULL;
    }
    return page;
}

static void note_page_versions(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const cJSON *page)
{
    bool changed = false;
    const cJSON *item;
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(page, PKG_KEY_ITEMS)) {
        cJSON *receipt = pkg_receipt_get(pkg, kind, pkg_json_string(item, PKG_KEY_ID));
        if (receipt) {
            changed |= note_latest(receipt, pkg_json_string(item, PKG_KEY_VERSION_ID),
                                   pkg_json_string(item, PKG_KEY_VERSION));
        }
    }
    if (changed) {
        (void)pkg_receipts_save(pkg); // Hints only; the next refresh rewrites them.
    }
    xSemaphoreGive(pkg->lock);
}

void pkg_run_refresh(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    char url[PKG_URL_SIZE], path[PKG_PATH_SIZE];
    if (snprintf(url, sizeof(url), "%s/api/v1/projects?%s", pkg->server_url, job->query) >= (int)sizeof(url) ||
            catalog_path(pkg, job->query, path, sizeof(path)) != ESP_OK) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "query too long");
        return;
    }
    pkg_job_progress(pkg, job, "fetch", 0, 0);
    char *body = NULL;
    size_t length = 0;
    int status = 0;
    esp_err_t err = pkg_fetch(pkg, job, url, PKG_API_MAX_BYTES, &body, &length, &status);
    if (!body) {
        pkg_fail_transfer(outcome, err, status);
        return;
    }
    cJSON *root = cJSON_ParseWithLength(body, length);
    free(body);
    cJSON *page = root ? compact_page(job->query, root) : NULL;
    cJSON_Delete(root);
    if (!page) {
        pkg_outcome_fail(outcome, root ? CLAW_PKG_ERR_NO_MEMORY : CLAW_PKG_ERR_SERVER, "malformed catalog");
        return;
    }
    err = pkg_write_json(path, page);
    if (err == ESP_OK) {
        evict_around(pkg, PKG_CATALOG_DIR, PKG_CATALOG_CACHE_MAX, path);
        note_page_versions(pkg, job->info.kind, page);
        outcome->result = "refreshed";
    } else {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "write catalog: %s", esp_err_to_name(err));
    }
    cJSON_Delete(page);
}

/* --- Update check --- */

static esp_err_t latest_version(claw_pkg_handle_t pkg, pkg_job_t *job, const char *id, pkg_outcome_t *outcome,
                                cJSON **out)
{
    char url[PKG_URL_SIZE];
    *out = NULL;
    ESP_RETURN_ON_ERROR(pkg_package_url(pkg, job->info.kind, id, url, sizeof(url)), TAG, "package URL");
    char *body = NULL;
    size_t length = 0;
    int status = 0;
    esp_err_t err = pkg_fetch(pkg, job, url, PKG_API_MAX_BYTES, &body, &length, &status);
    if (!body && err == ESP_OK && status == PKG_HTTP_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!body) {
        pkg_fail_transfer(outcome, err, status);
        return ESP_FAIL;
    }
    *out = cJSON_ParseWithLength(body, length);
    free(body);
    if (!*out) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "malformed package");
        return ESP_FAIL;
    }
    return ESP_OK;
}

void pkg_run_check(claw_pkg_handle_t pkg, pkg_job_t *job, pkg_outcome_t *outcome)
{
    claw_pkg_kind_t kind = job->info.kind;
    cJSON *ids = cJSON_CreateArray();
    xSemaphoreTake(pkg->lock, portMAX_DELAY);
    const cJSON *receipt;
    cJSON_ArrayForEach(receipt, cJSON_GetObjectItemCaseSensitive(pkg->receipts, claw_pkg_kind_name(kind))) {
        if (ids) {
            cJSON_AddItemToArray(ids, cJSON_CreateString(receipt->string));
        }
    }
    xSemaphoreGive(pkg->lock);
    if (!ids) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_NO_MEMORY, "out of memory");
        return;
    }
    const int count = cJSON_GetArraySize(ids);
    bool changed = false;
    const cJSON *id;
    int index = 0;
    cJSON_ArrayForEach(id, ids) {
        pkg_job_progress(pkg, job, "check", index++, count);
        cJSON *latest = NULL;
        esp_err_t err = cJSON_IsString(id) ? latest_version(pkg, job, id->valuestring, outcome, &latest) : ESP_FAIL;
        if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
            break;
        }
        xSemaphoreTake(pkg->lock, portMAX_DELAY);
        cJSON *target = pkg_receipt_get(pkg, kind, id->valuestring);
        if (target) {
            changed |= note_latest(target, pkg_json_string(latest, PKG_KEY_VERSION_ID),
                                   pkg_json_string(latest, PKG_KEY_VERSION));
        }
        xSemaphoreGive(pkg->lock);
        cJSON_Delete(latest);
    }
    cJSON_Delete(ids);
    if (changed) {
        xSemaphoreTake(pkg->lock, portMAX_DELAY);
        esp_err_t err = pkg_receipts_save(pkg);
        xSemaphoreGive(pkg->lock);
        if (err != ESP_OK) {
            pkg_outcome_fail(outcome, CLAW_PKG_ERR_STORAGE, "save receipts: %s", esp_err_to_name(err));
        }
    }
    outcome->result = "checked";
}

/* --- Queries --- */

static const char *item_state(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const cJSON *item)
{
    const claw_pkg_installer_t *installer = &pkg->installers[kind];
    const char *id = pkg_json_string(item, PKG_KEY_ID);
    claw_pkg_presence_t presence = installer->presence(installer->ctx, id);
    if (presence == CLAW_PKG_BUILTIN) {
        return "builtin";
    }
    const cJSON *receipt = presence == CLAW_PKG_PRESENT ? pkg_receipt_get(pkg, kind, id) : NULL;
    const char *installed = pkg_json_string(receipt, PKG_KEY_VERSION_ID);
    const char *published = pkg_json_string(item, PKG_KEY_VERSION_ID);
    if (installed && published) {
        return strcmp(installed, published) ? "update" : "installed";
    }
    if (presence == CLAW_PKG_PRESENT) {
        return "local";
    }
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(item, PKG_KEY_SIZE);
    if (cJSON_IsNumber(size) && size->valuedouble > (double)pkg_max_bundle_bytes(installer)) {
        return "too_large";
    }
    return "available";
}

static bool localize(cJSON *item, const char *lang)
{
    const cJSON *i18n = cJSON_GetObjectItemCaseSensitive(item, PKG_KEY_DESC_I18N);
    const char *text = lang && lang[0] ? pkg_json_string(i18n, lang) : NULL;
    bool ok = !text || set_string(item, PKG_KEY_DESC, text);
    cJSON_DeleteItemFromObjectCaseSensitive(item, PKG_KEY_DESC_I18N);
    return ok;
}

esp_err_t claw_pkg_catalog(claw_pkg_handle_t handle, const claw_pkg_query_t *query, char **out_json)
{
    ESP_RETURN_ON_FALSE(handle && query && (unsigned)query->kind < CLAW_PKG_KIND_MAX && out_json, ESP_ERR_INVALID_ARG,
                        TAG, "invalid args");
    *out_json = NULL;
    char *text = NULL, path[PKG_PATH_SIZE];
    ESP_RETURN_ON_ERROR(pkg_query_string(query, &text), TAG, "invalid query");
    esp_err_t err = catalog_path(handle, text, path, sizeof(path));
    cJSON *page = NULL;
    if (err == ESP_OK) {
        err = pkg_read_json(path, &page);
    }
    if (err == ESP_OK && strcmp(pkg_json_string(page, PKG_KEY_QUERY) ? pkg_json_string(page, PKG_KEY_QUERY) : "",
                                text)) {
        err = ESP_ERR_NOT_FOUND; // Key collision with another query.
    }
    free(text);
    cJSON *item, *items = err == ESP_OK ? cJSON_GetObjectItemCaseSensitive(page, PKG_KEY_ITEMS) : NULL;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    cJSON_ArrayForEach(item, items) {
        if (!set_string(item, PKG_KEY_STATE, item_state(handle, query->kind, item)) || !localize(item, query->lang)) {
            err = ESP_ERR_NO_MEM;
            break;
        }
    }
    xSemaphoreGive(handle->lock);
    if (err == ESP_OK) {
        cJSON_DeleteItemFromObjectCaseSensitive(page, PKG_KEY_QUERY);
        *out_json = cJSON_PrintUnformatted(page);
        err = *out_json ? ESP_OK : ESP_ERR_NO_MEM;
    }
    cJSON_Delete(page);
    return err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_INVALID_SIZE ? ESP_FAIL : err;
}

esp_err_t claw_pkg_installed(claw_pkg_handle_t handle, claw_pkg_kind_t kind, char **out_json)
{
    ESP_RETURN_ON_FALSE(handle && (unsigned)kind < CLAW_PKG_KIND_MAX && out_json, ESP_ERR_INVALID_ARG, TAG,
                        "invalid args");
    static const char *const copied[] = {PKG_KEY_VERSION, PKG_KEY_VERSION_ID, PKG_KEY_PROJECT_ID, PKG_KEY_LATEST};
    *out_json = NULL;
    cJSON *list = cJSON_CreateArray();
    bool ok = list != NULL;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    const cJSON *receipt;
    const cJSON *table = ok ? cJSON_GetObjectItemCaseSensitive(handle->receipts, claw_pkg_kind_name(kind)) : NULL;
    cJSON_ArrayForEach(receipt, table) {
        cJSON *entry = cJSON_CreateObject();
        ok = entry && cJSON_AddItemToArray(list, entry) && cJSON_AddStringToObject(entry, PKG_KEY_ID, receipt->string);
        for (size_t i = 0; ok && i < sizeof(copied) / sizeof(copied[0]); ++i) {
            const char *value = pkg_json_string(receipt, copied[i]);
            ok = !value || cJSON_AddStringToObject(entry, copied[i], value);
        }
        const char *latest = pkg_json_string(receipt, PKG_KEY_LATEST_ID);
        const char *current = pkg_json_string(receipt, PKG_KEY_VERSION_ID);
        ok = ok && cJSON_AddBoolToObject(entry, PKG_KEY_UPDATE, latest && current && strcmp(latest, current));
        if (!ok) {
            break;
        }
    }
    xSemaphoreGive(handle->lock);
    if (ok) {
        *out_json = cJSON_PrintUnformatted(list);
        ok = *out_json != NULL;
    }
    cJSON_Delete(list);
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

typedef struct {
    claw_pkg_handle_t pkg;
    claw_pkg_kind_t kind;
    cJSON *list;
    bool ok;
} local_list_t;

static void visit_local(void *arg, const char *id)
{
    local_list_t *state = arg;
    cJSON *entry = state->ok ? cJSON_CreateObject() : NULL;
    if (!entry || !cJSON_AddItemToArray(state->list, entry)) {
        cJSON_Delete(entry);
        state->ok = false;
        return;
    }
    xSemaphoreTake(state->pkg->lock, portMAX_DELAY);
    bool store = pkg_receipt_get(state->pkg, state->kind, id) != NULL;
    xSemaphoreGive(state->pkg->lock);
    state->ok = cJSON_AddStringToObject(entry, PKG_KEY_ID, id) &&
                cJSON_AddStringToObject(entry, PKG_KEY_SOURCE, store ? PKG_SOURCE_STORE : PKG_SOURCE_LOCAL);
}

esp_err_t claw_pkg_local(claw_pkg_handle_t handle, claw_pkg_kind_t kind, char **out_json)
{
    ESP_RETURN_ON_FALSE(handle && (unsigned)kind < CLAW_PKG_KIND_MAX && out_json, ESP_ERR_INVALID_ARG, TAG,
                        "invalid args");
    *out_json = NULL;
    const claw_pkg_installer_t *installer = &handle->installers[kind];
    local_list_t state = {
        .pkg = handle,
        .kind = kind,
        .list = cJSON_CreateArray(),
    };
    state.ok = state.list != NULL;
    esp_err_t err = state.ok ? installer->list(installer->ctx, visit_local, &state) : ESP_ERR_NO_MEM;
    if (err == ESP_OK && state.ok) {
        *out_json = cJSON_PrintUnformatted(state.list);
    }
    cJSON_Delete(state.list);
    if (err != ESP_OK) {
        return err;
    }
    return *out_json ? ESP_OK : ESP_ERR_NO_MEM;
}

/* --- Icons --- */

static const char *const s_icon_types[][2] = {
    {"\x89PNG", "png"},
    {"\xFF\xD8\xFF", "jpg"},
};

uint32_t pkg_icon_key(const char *url)
{
    return text_key(url);
}

static esp_err_t icon_path(claw_pkg_handle_t pkg, uint32_t key, const char *extension, char *path, size_t size)
{
    char name[PKG_CACHE_KEY_SIZE];
    snprintf(name, sizeof(name), "%08x.%s", (unsigned)key, extension);
    return pkg_store_path(pkg, true, PKG_ICONS_DIR, name, path, size);
}

esp_err_t pkg_icon_find(claw_pkg_handle_t pkg, uint32_t key, char *path, size_t size)
{
    for (size_t i = 0; i < sizeof(s_icon_types) / sizeof(s_icon_types[0]); ++i) {
        char candidate[PKG_PATH_SIZE];
        struct stat st;
        if (icon_path(pkg, key, s_icon_types[i][1], candidate, sizeof(candidate)) == ESP_OK &&
                !stat(candidate, &st) && S_ISREG(st.st_mode)) {
            return strlcpy(path, candidate, size) < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

void pkg_run_icon(claw_pkg_handle_t pkg, const char *url, uint32_t key, bool *ok)
{
    *ok = false;
    char *body = NULL;
    size_t length = 0;
    int status = 0;
    if (pkg_fetch(pkg, NULL, url, PKG_ICON_MAX_BYTES, &body, &length, &status) != ESP_OK || !body) {
        free(body);
        return;
    }
    const char *extension = NULL;
    for (size_t i = 0; i < sizeof(s_icon_types) / sizeof(s_icon_types[0]) && !extension; ++i) {
        size_t magic = strlen(s_icon_types[i][0]);
        if (length >= magic && !memcmp(body, s_icon_types[i][0], magic)) {
            extension = s_icon_types[i][1];
        }
    }
    char path[PKG_PATH_SIZE];
    if (extension && icon_path(pkg, key, extension, path, sizeof(path)) == ESP_OK &&
            claw_utils_file_write_atomic(path, body, length) == ESP_OK) {
        *ok = true;
        evict_around(pkg, PKG_ICONS_DIR, PKG_ICON_CACHE_MAX, path);
    }
    free(body);
}
