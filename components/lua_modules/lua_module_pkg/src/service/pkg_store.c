/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "claw_utils_file.h"
#include "esp_check.h"
#include "esp_log.h"

#define PKG_STORE_FILE_MAX (96 * 1024)

static const char *TAG = "claw_pkg";

esp_err_t pkg_store_path(claw_pkg_handle_t pkg, bool cache, const char *a, const char *b, char *out, size_t size)
{
    const char *root = cache ? pkg->cache_dir : pkg->data_dir;
    int length = b ? snprintf(out, size, "%s/%s/%s", root, a, b) : snprintf(out, size, "%s/%s", root, a);
    return length > 0 && (size_t)length < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

const char *pkg_json_string(const cJSON *object, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

esp_err_t pkg_read_json(const char *path, cJSON **out)
{
    *out = NULL;
    ESP_RETURN_ON_ERROR(claw_utils_file_restore_backup(path), TAG, "Restore %s", path);
    FILE *file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    esp_err_t err = ESP_OK;
    char *text = malloc(PKG_STORE_FILE_MAX + 1);
    size_t length = text ? fread(text, 1, PKG_STORE_FILE_MAX + 1, file) : 0;
    if (!text) {
        err = ESP_ERR_NO_MEM;
    } else if (ferror(file)) {
        err = ESP_FAIL;
    } else if (length > PKG_STORE_FILE_MAX) {
        err = ESP_ERR_INVALID_SIZE;
    } else {
        text[length] = '\0';
        *out = cJSON_Parse(text);
        err = *out ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    }
    fclose(file);
    free(text);
    return err;
}

esp_err_t pkg_write_json(const char *path, const cJSON *json)
{
    char *text = cJSON_PrintUnformatted(json);
    ESP_RETURN_ON_FALSE(text, ESP_ERR_NO_MEM, TAG, "no memory to encode %s", path);
    esp_err_t err = claw_utils_file_write_atomic(path, text, strlen(text));
    free(text);
    return err;
}

/* --- Receipts --- */

static esp_err_t receipts_path(claw_pkg_handle_t pkg, char *path, size_t size)
{
    return pkg_store_path(pkg, false, PKG_RECEIPTS_FILE, NULL, path, size);
}

static cJSON *kind_table(claw_pkg_handle_t pkg, claw_pkg_kind_t kind)
{
    return cJSON_GetObjectItemCaseSensitive(pkg->receipts, claw_pkg_kind_name(kind));
}

// Drops malformed entries and receipts of packages deleted behind the store's back.
static bool prune_receipts(claw_pkg_handle_t pkg, claw_pkg_kind_t pending_kind, const char *pending_id)
{
    bool changed = false;
    for (claw_pkg_kind_t kind = 0; kind < CLAW_PKG_KIND_MAX; ++kind) {
        const char *name = claw_pkg_kind_name(kind);
        cJSON *table = cJSON_GetObjectItemCaseSensitive(pkg->receipts, name);
        if (!cJSON_IsObject(table)) {
            cJSON_DeleteItemFromObjectCaseSensitive(pkg->receipts, name);
            table = cJSON_AddObjectToObject(pkg->receipts, name);
            changed = true;
        }
        const claw_pkg_installer_t *installer = &pkg->installers[kind];
        cJSON *item = table ? table->child : NULL;
        while (item) {
            cJSON *next = item->next;
            // An unsettled package may still have its only live copy in the backup directory.
            if (pending_id && kind == pending_kind && item->string && !strcmp(item->string, pending_id)) {
                item = next;
                continue;
            }
            if (!cJSON_IsObject(item) || !claw_pkg_id_is_valid(item->string) ||
                    !pkg_json_string(item, PKG_KEY_VERSION_ID) || !pkg_json_string(item, PKG_KEY_REVISION) ||
                    installer->presence(installer->ctx, item->string) != CLAW_PKG_PRESENT) {
                cJSON_Delete(cJSON_DetachItemViaPointer(table, item));
                changed = true;
            }
            item = next;
        }
    }
    return changed;
}

static esp_err_t load_receipts(claw_pkg_handle_t pkg, claw_pkg_kind_t pending_kind, const char *pending_id)
{
    char path[PKG_PATH_SIZE];
    ESP_RETURN_ON_ERROR(receipts_path(pkg, path, sizeof(path)), TAG, "receipts path");
    esp_err_t err = pkg_read_json(path, &pkg->receipts);
    if (err == ESP_ERR_NO_MEM) {
        return err;
    }
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Unreadable receipts reset: %s", esp_err_to_name(err));
    }
    if (!cJSON_IsObject(pkg->receipts)) {
        cJSON_Delete(pkg->receipts);
        pkg->receipts = cJSON_CreateObject();
        ESP_RETURN_ON_FALSE(pkg->receipts, ESP_ERR_NO_MEM, TAG, "no memory for receipts");
    }
    if (prune_receipts(pkg, pending_kind, pending_id) && err != ESP_ERR_NOT_FOUND) {
        return pkg_receipts_save(pkg);
    }
    return ESP_OK;
}

esp_err_t pkg_receipts_save(claw_pkg_handle_t pkg)
{
    char path[PKG_PATH_SIZE];
    ESP_RETURN_ON_ERROR(receipts_path(pkg, path, sizeof(path)), TAG, "receipts path");
    return pkg_write_json(path, pkg->receipts);
}

cJSON *pkg_receipt_get(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id)
{
    return cJSON_GetObjectItemCaseSensitive(kind_table(pkg, kind), id);
}

esp_err_t pkg_receipt_put(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id, cJSON *receipt)
{
    cJSON *table = kind_table(pkg, kind);
    if (!table) {
        cJSON_Delete(receipt);
        return ESP_ERR_INVALID_STATE;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(table, id);
    if (!cJSON_AddItemToObject(table, id, receipt)) {
        cJSON_Delete(receipt);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool pkg_receipt_drop(claw_pkg_handle_t pkg, claw_pkg_kind_t kind, const char *id)
{
    cJSON *receipt = cJSON_DetachItemFromObjectCaseSensitive(kind_table(pkg, kind), id);
    cJSON_Delete(receipt);
    return receipt != NULL;
}

/* --- Commit journal --- */

static esp_err_t journal_path(claw_pkg_handle_t pkg, char *path, size_t size)
{
    return pkg_store_path(pkg, false, PKG_JOURNAL_FILE, NULL, path, size);
}

esp_err_t pkg_journal_write(claw_pkg_handle_t pkg, const cJSON *journal)
{
    char path[PKG_PATH_SIZE];
    ESP_RETURN_ON_ERROR(journal_path(pkg, path, sizeof(path)), TAG, "journal path");
    return pkg_write_json(path, journal);
}

esp_err_t pkg_journal_clear(claw_pkg_handle_t pkg)
{
    char path[PKG_PATH_SIZE];
    ESP_RETURN_ON_ERROR(journal_path(pkg, path, sizeof(path)), TAG, "journal path");
    char backup[PKG_PATH_SIZE + sizeof(".bak")];
    snprintf(backup, sizeof(backup), "%s.bak", path);
    bool ok = (unlink(path) == 0 || errno == ENOENT) && (unlink(backup) == 0 || errno == ENOENT);
    return ok ? ESP_OK : ESP_FAIL;
}

// The journal names the revision a commit produces, so the installed tree tells whether it landed.
esp_err_t pkg_recover(claw_pkg_handle_t pkg)
{
    char path[PKG_PATH_SIZE];
    ESP_RETURN_ON_ERROR(journal_path(pkg, path, sizeof(path)), TAG, "journal path");
    cJSON *journal = NULL;
    esp_err_t journal_err = pkg_read_json(path, &journal);
    if (journal_err == ESP_ERR_NO_MEM) {
        return journal_err;
    }
    claw_pkg_kind_t kind = CLAW_PKG_KIND_MAX;
    const char *id = pkg_json_string(journal, PKG_KEY_ID);
    const char *revision = pkg_json_string(journal, PKG_KEY_REVISION);
    cJSON *receipt = cJSON_GetObjectItemCaseSensitive(journal, PKG_KEY_RECEIPT);
    bool valid = journal_err == ESP_OK && claw_pkg_kind_from_name(pkg_json_string(journal, PKG_KEY_KIND), &kind) &&
                 claw_pkg_id_is_valid(id) && revision && cJSON_IsObject(receipt);
    const claw_pkg_installer_t *installer = valid ? &pkg->installers[kind] : NULL;
    esp_err_t recovery = installer ? installer->recover(installer->ctx, id) : ESP_OK;
    esp_err_t err = load_receipts(pkg, kind, recovery == ESP_OK ? NULL : id);
    if (err == ESP_OK && installer && recovery == ESP_OK) {
        char current[CLAW_PKG_REVISION_SIZE] = {0};
        recovery = installer->installed_revision(installer->ctx, id, current);
        if (recovery == ESP_ERR_NOT_FOUND) {
            recovery = ESP_OK;
        } else if (recovery == ESP_OK && !strcmp(current, revision)) {
            recovery = pkg_receipt_put(pkg, kind, id, cJSON_DetachItemViaPointer(journal, receipt));
            if (recovery == ESP_OK) {
                recovery = pkg_receipts_save(pkg);
            }
        }
    }
    if (recovery != ESP_OK) {
        ESP_LOGW(TAG, "Recovering %s failed: %s", id, esp_err_to_name(recovery));
    } else if (err == ESP_OK && journal_err != ESP_ERR_NOT_FOUND) {
        if (!valid) {
            ESP_LOGW(TAG, "Discarding unreadable commit journal: %s",
                     esp_err_to_name(journal_err == ESP_OK ? ESP_ERR_INVALID_RESPONSE : journal_err));
        }
        err = pkg_journal_clear(pkg);
    }
    cJSON_Delete(journal);
    return err;
}

/* --- Cache eviction --- */

#define PKG_CACHE_SCAN_MAX 128
#define PKG_CACHE_NAME_MAX 32

typedef struct {
    char name[PKG_CACHE_NAME_MAX];
    time_t mtime;
} cache_entry_t;

static int newest_first(const void *a, const void *b)
{
    time_t left = ((const cache_entry_t *)a)->mtime, right = ((const cache_entry_t *)b)->mtime;
    return left > right ? -1 : left < right;
}

// Cache files are written by the worker only, so names stay short and the directory small.
void pkg_cache_evict(const char *directory, size_t max_files, const char *keep)
{
    cache_entry_t *entries = calloc(PKG_CACHE_SCAN_MAX, sizeof(*entries));
    DIR *dir = entries ? opendir(directory) : NULL;
    if (!dir) {
        free(entries);
        return;
    }
    size_t count = 0;
    char path[PKG_PATH_SIZE];
    struct dirent *item;
    while (count < PKG_CACHE_SCAN_MAX && (item = readdir(dir))) {
        struct stat st;
        if (item->d_name[0] == '.' || strlen(item->d_name) >= PKG_CACHE_NAME_MAX || !strcmp(item->d_name, keep) ||
                snprintf(path, sizeof(path), "%s/%s", directory, item->d_name) >= (int)sizeof(path) ||
                stat(path, &st) || !S_ISREG(st.st_mode)) {
            continue;
        }
        strlcpy(entries[count].name, item->d_name, PKG_CACHE_NAME_MAX);
        entries[count++].mtime = st.st_mtime;
    }
    closedir(dir);
    qsort(entries, count, sizeof(*entries), newest_first);
    for (size_t i = max_files ? max_files - 1 : 0; i < count; ++i) {
        snprintf(path, sizeof(path), "%s/%s", directory, entries[i].name);
        unlink(path);
    }
    free(entries);
}
