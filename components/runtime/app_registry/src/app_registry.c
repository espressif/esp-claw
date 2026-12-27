/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_registry.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "claw_json.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define APP_REGISTRY_MAX_ROOTS 4
#define APP_REGISTRY_MAX_LISTENERS 4
#define APP_REGISTRY_MANIFEST_MAX_BYTES 4096
#define APP_REGISTRY_SCHEMA_VERSION 1
#define APP_REGISTRY_LOCK_TIMEOUT_MS 5000
#define APP_REGISTRY_MANIFEST_NAME "launcher.json"

static const char *TAG = "app_registry";

typedef enum {
    REGISTRY_REQUIRE_ALL,
    REGISTRY_KEEP_SYSTEM,
} registry_capacity_policy_t;

typedef struct {
    char *app_id;
    char *app_dir;
    char *display_name;
    char *entry;
    char *icon;
    char *args_json;
    char *commands_json;
    bool background;
    int order;
    bool visible;
    app_registry_manage_mode_t manage_mode;
} app_registry_owned_entry_t;

typedef struct {
    app_registry_changed_cb_t callback;
    void *user_ctx;
} app_registry_listener_t;

typedef struct {
    bool initialized;
    SemaphoreHandle_t lock;
    char *roots[APP_REGISTRY_MAX_ROOTS];
    size_t root_count;
    app_registry_owned_entry_t *entries;
    size_t entry_count;
    app_registry_listener_t listeners[APP_REGISTRY_MAX_LISTENERS];
} app_registry_state_t;

static app_registry_state_t s_registry;

static char *path_join_dup(const char *dir, const char *name)
{
    int length;
    char *path;

    if (!dir || !name) {
        return NULL;
    }
    length = snprintf(NULL, 0, "%s/%s", dir, name);
    if (length < 0) {
        return NULL;
    }
    path = malloc((size_t)length + 1);
    if (path) {
        snprintf(path, (size_t)length + 1, "%s/%s", dir, name);
    }
    return path;
}

static bool has_suffix(const char *value, const char *suffix)
{
    size_t value_len;
    size_t suffix_len;

    if (!value || !suffix) {
        return false;
    }
    value_len = strlen(value);
    suffix_len = strlen(suffix);
    return value_len >= suffix_len && strcmp(value + value_len - suffix_len, suffix) == 0;
}

static bool relative_path_is_valid(const char *path)
{
    return path && path[0] && path[0] != '/' && !strstr(path, "..") && !strchr(path, '\\');
}

bool app_registry_id_is_valid(const char *app_id)
{
    size_t len;

    if (!app_id || !app_id[0]) {
        return false;
    }
    len = strlen(app_id);
    if (len > APP_REGISTRY_ID_MAX_LEN) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char ch = app_id[i];
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
            return false;
        }
    }
    return true;
}

static esp_err_t read_file_dup(const char *path, char **out_text)
{
    FILE *file;
    char *text;
    long size;
    size_t read_bytes;

    if (!path || !out_text) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_text = NULL;
    file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return ESP_FAIL;
    }
    size = ftell(file);
    if (size < 0 || size > APP_REGISTRY_MANIFEST_MAX_BYTES || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return size > APP_REGISTRY_MANIFEST_MAX_BYTES ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
    }
    text = calloc(1, (size_t)size + 1);
    if (!text) {
        fclose(file);
        return ESP_ERR_NO_MEM;
    }
    read_bytes = fread(text, 1, (size_t)size, file);
    bool failed = ferror(file) != 0;
    fclose(file);
    if (failed || read_bytes != (size_t)size || memchr(text, 0, read_bytes)) {
        free(text);
        return ESP_FAIL;
    }
    *out_text = text;
    return ESP_OK;
}

static bool bounded_string(const cJSON *value, size_t maximum)
{
    return cJSON_IsString(value) && value->valuestring[0] && strlen(value->valuestring) <= maximum;
}

static bool command_permissions_valid(const cJSON *commands)
{
    if (!commands) {
        return true;
    }
    if (!cJSON_IsObject(commands)) {
        return false;
    }
    const cJSON *command, *field, *item;
    cJSON_ArrayForEach(command, commands) {
        if (!app_registry_id_is_valid(command->string) || !cJSON_IsObject(command) ||
                cJSON_GetObjectItemCaseSensitive(commands, command->string) != command) {
            return false;
        }
        cJSON_ArrayForEach(field, command) {
            bool apps = !strcmp(field->string, "apps");
            if ((!apps && strcmp(field->string, "rules")) || !cJSON_IsArray(field) ||
                    cJSON_GetObjectItemCaseSensitive(command, field->string) != field) {
                return false;
            }
            cJSON_ArrayForEach(item, field) {
                if (apps) {
                    if (!cJSON_IsString(item) || !app_registry_id_is_valid(item->valuestring)) {
                        return false;
                    }
                } else if (!cJSON_IsObject(item) || cJSON_GetArraySize(item) != 2 ||
                           !bounded_string(cJSON_GetObjectItemCaseSensitive(item, "id"), 63) ||
                           !bounded_string(cJSON_GetObjectItemCaseSensitive(item, "principal"), 127)) {
                    return false;
                }
            }
        }
    }
    return true;
}

static void free_entry(app_registry_owned_entry_t *entry)
{
    if (!entry) {
        return;
    }
    free(entry->app_id);
    free(entry->app_dir);
    free(entry->display_name);
    free(entry->entry);
    free(entry->icon);
    free(entry->args_json);
    free(entry->commands_json);
    memset(entry, 0, sizeof(*entry));
}

static void free_entries(app_registry_owned_entry_t *entries, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        free_entry(&entries[i]);
    }
    free(entries);
}

static void validation_issue(app_registry_validation_issue_t *issue, const char *field,
                             const char *path, const char *message)
{
    if (!issue) {
        return;
    }
    issue->field = field;
    issue->message = message;
    issue->path = path ? strdup(path) : NULL;
}

static esp_err_t parse_manifest(const char *app_id, const char *app_dir, app_registry_manage_mode_t manage_mode,
                                bool complete, app_registry_owned_entry_t *out, app_registry_validation_issue_t *issue)
{
    char *manifest_path = path_join_dup(app_dir, APP_REGISTRY_MANIFEST_NAME);
    char *text = NULL;
    cJSON *root = NULL;
    esp_err_t err;

    if (!manifest_path || !out) {
        free(manifest_path);
        return !out ? ESP_ERR_INVALID_ARG : ESP_ERR_NO_MEM;
    }
    err = read_file_dup(manifest_path, &text);
    if (err != ESP_OK) {
        validation_issue(issue, NULL, APP_REGISTRY_MANIFEST_NAME,
                         err == ESP_ERR_NOT_FOUND ? "Upload launcher.json to the package root" :
                         err == ESP_ERR_INVALID_SIZE ? "launcher.json exceeds the manifest size limit" :
                         "Cannot read launcher.json as a text file");
        if (err == ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "app manifest missing: id=%s path=%s", app_id, manifest_path);
        } else {
            ESP_LOGW(TAG, "read app manifest failed: id=%s err=%s", app_id, esp_err_to_name(err));
        }
        free(manifest_path);
        return err;
    }
    root = claw_json_parse_bounded(text, strlen(text), APP_REGISTRY_MANIFEST_MAX_BYTES);
    free(text);
    if (!cJSON_IsObject(root)) {
        validation_issue(issue, NULL, APP_REGISTRY_MANIFEST_NAME, "Expected a valid bounded JSON object");
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }
    const cJSON *member;
    cJSON_ArrayForEach(member, root) {
        for (const cJSON *previous = root->child; previous != member; previous = previous->next) {
            if (!strcmp(previous->string, member->string)) {
                validation_issue(issue, NULL, APP_REGISTRY_MANIFEST_NAME, "Remove duplicate top-level JSON fields");
                err = ESP_ERR_INVALID_ARG;
                goto cleanup;
            }
        }
    }

    cJSON *schema = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    cJSON *entry = cJSON_GetObjectItemCaseSensitive(root, "entry");
    cJSON *icon = cJSON_GetObjectItemCaseSensitive(root, "icon");
    cJSON *display_name = cJSON_GetObjectItemCaseSensitive(root, "display_name");
    cJSON *args = cJSON_GetObjectItemCaseSensitive(root, "args");
    cJSON *order = cJSON_GetObjectItemCaseSensitive(root, "order");
    cJSON *visible = cJSON_GetObjectItemCaseSensitive(root, "visible");
    cJSON *mode = cJSON_GetObjectItemCaseSensitive(root, "run_mode");
    cJSON *commands = cJSON_GetObjectItemCaseSensitive(root, "commands");
    bool has_icon = icon != NULL;
    bool has_args = args != NULL;
    const char *bad = NULL, *hint = NULL;
    if (!cJSON_IsNumber(schema) || schema->valuedouble != (double)schema->valueint || schema->valueint != APP_REGISTRY_SCHEMA_VERSION) {
        bad = "schema_version"; hint = "Use schema_version 1";
    } else if (!cJSON_IsString(id) || !app_registry_id_is_valid(id->valuestring) || strcmp(id->valuestring, app_id)) {
        bad = "id"; hint = "Set id to the App id passed to app.begin";
    } else if (!cJSON_IsString(entry) || !relative_path_is_valid(entry->valuestring) || !has_suffix(entry->valuestring, ".lua")) {
        bad = "entry"; hint = "Use a package-relative .lua entry path";
    } else if (has_icon && (!cJSON_IsString(icon) || !relative_path_is_valid(icon->valuestring) ||
                            (!has_suffix(icon->valuestring, ".jpg") && !has_suffix(icon->valuestring, ".jpeg")))) {
        bad = "icon"; hint = "Use a package-relative .jpg or .jpeg path, or omit icon";
    } else if (display_name && (!cJSON_IsString(display_name) || !display_name->valuestring || !display_name->valuestring[0])) {
        bad = "display_name"; hint = "Use a nonempty string";
    } else if (has_args && !cJSON_IsObject(args)) {
        bad = "args"; hint = "Use a JSON object for default App arguments";
    } else if (order && (!cJSON_IsNumber(order) || order->valuedouble != (double)order->valueint)) {
        bad = "order"; hint = "Use an integer for Launcher ordering";
    } else if (visible && !cJSON_IsBool(visible)) {
        bad = "visible"; hint = "Use true or false";
    } else if (mode && (!cJSON_IsString(mode) ||
                        (strcmp(mode->valuestring, "foreground") && strcmp(mode->valuestring, "background")))) {
        bad = "run_mode"; hint = "Choose foreground or background";
    } else if (!command_permissions_valid(commands)) {
        bad = "commands"; hint = "Declare command names with apps or native principal/rule allowlists";
    }
    if (bad) {
        validation_issue(issue, bad, APP_REGISTRY_MANIFEST_NAME, hint);
        err = ESP_ERR_INVALID_ARG;
        goto cleanup;
    }

    out->app_id = strdup(app_id);
    out->app_dir = strdup(app_dir);
    out->display_name = strdup(display_name ? display_name->valuestring : app_id);
    out->entry = path_join_dup(app_dir, entry->valuestring);
    out->icon = has_icon ? path_join_dup(app_dir, icon->valuestring) : NULL;
    out->args_json = has_args ? cJSON_PrintUnformatted(args) : strdup("{}");
    out->commands_json = commands && commands->child ? cJSON_PrintUnformatted(commands) : NULL;
    out->background = mode && !strcmp(mode->valuestring, "background");
    out->order = order ? order->valueint : 0;
    out->visible = visible ? cJSON_IsTrue(visible) : true;
    out->manage_mode = manage_mode;
    if (!out->app_id || !out->app_dir || !out->display_name || !out->entry || !out->args_json ||
            (commands && commands->child && !out->commands_json) || (has_icon && !out->icon)) {
        err = ESP_ERR_NO_MEM;
        goto cleanup;
    }
    // A visible DATA entry must fit the launcher before it can shadow a SYSTEM app.
    if (complete || out->visible) {
        if (strlen(out->entry) >= APP_REGISTRY_EXEC_PATH_BYTES) {
            bad = "entry";
        } else if (complete && out->icon && strlen(out->icon) >= APP_REGISTRY_EXEC_PATH_BYTES) {
            bad = "icon";
        } else if (out->visible && strlen(out->display_name) >= APP_REGISTRY_LAUNCHER_TITLE_BYTES) {
            bad = "display_name";
        } else if (out->visible && strlen(out->args_json) >= APP_REGISTRY_LAUNCHER_ARGS_BYTES) {
            bad = "args";
        }
        if (bad) {
            validation_issue(issue, bad, APP_REGISTRY_MANIFEST_NAME, "Field exceeds the Launcher byte limit; see app.reference(spec)");
            err = ESP_ERR_INVALID_SIZE;
            goto cleanup;
        }
    }

    struct stat st = {0};
    if (stat(out->entry, &st) != 0 || !S_ISREG(st.st_mode)) {
        validation_issue(issue, "entry", entry->valuestring, "Upload the referenced entry script at this path");
        ESP_LOGW(TAG, "app entry missing: id=%s path=%s", app_id, out->entry);
        err = ESP_ERR_NOT_FOUND;
        goto cleanup;
    }
    if (out->icon && (stat(out->icon, &st) != 0 || !S_ISREG(st.st_mode))) {
        if (complete) {
            validation_issue(issue, "icon", icon->valuestring, "Upload the referenced JPEG or omit icon to use the default");
            err = ESP_ERR_NOT_FOUND;
            goto cleanup;
        }
        ESP_LOGW(TAG, "app icon missing, using default: id=%s path=%s", app_id, out->icon);
        free(out->icon);
        out->icon = NULL;
    }
    err = ESP_OK;

cleanup:
    if (err != ESP_OK) {
        free_entry(out);
        if (err != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "invalid app manifest: id=%s path=%s err=%s", app_id, manifest_path, esp_err_to_name(err));
        }
    }
    cJSON_Delete(root);
    free(manifest_path);
    return err;
}

static app_registry_owned_entry_t *find_entry(app_registry_owned_entry_t *entries, size_t count, const char *app_id)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(entries[i].app_id, app_id) == 0) {
            return &entries[i];
        }
    }
    return NULL;
}

static esp_err_t append_entry(app_registry_owned_entry_t **entries, size_t *count, app_registry_owned_entry_t *entry)
{
    app_registry_owned_entry_t *grown;

    if (*count >= APP_REGISTRY_MAX_ENTRIES) {
        return ESP_ERR_INVALID_SIZE;
    }
    grown = realloc(*entries, sizeof(*grown) * (*count + 1));
    if (!grown) {
        return ESP_ERR_NO_MEM;
    }
    *entries = grown;
    (*entries)[*count] = *entry;
    memset(entry, 0, sizeof(*entry));
    (*count)++;
    return ESP_OK;
}

static esp_err_t load_root(const char *root_dir, app_registry_manage_mode_t manage_mode, app_registry_owned_entry_t **entries,
                           size_t *count, registry_capacity_policy_t policy)
{
    DIR *dir;
    struct dirent *item;

    dir = opendir(root_dir);
    if (!dir) {
        if (errno == ENOENT) {
            ESP_LOGI(TAG, "apps root not present, skipping: %s", root_dir);
            return ESP_OK;
        }
        ESP_LOGE(TAG, "open apps root failed: path=%s errno=%d", root_dir, errno);
        return ESP_FAIL;
    }
    while ((item = readdir(dir)) != NULL) {
        char *app_dir;
        struct stat st = {0};
        app_registry_owned_entry_t entry = {0};

        if (item->d_name[0] == '.' || !app_registry_id_is_valid(item->d_name)) {
            continue;
        }
        app_dir = path_join_dup(root_dir, item->d_name);
        if (!app_dir) {
            closedir(dir);
            return ESP_ERR_NO_MEM;
        }
        if (stat(app_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
            free(app_dir);
            continue;
        }
        app_registry_owned_entry_t *existing = find_entry(*entries, *count, item->d_name);
        if (existing && manage_mode == APP_REGISTRY_MANAGE_MODE_READONLY) {
            ESP_LOGW(TAG, "app id %s in %s is shadowed", item->d_name, root_dir);
            free(app_dir);
            continue;
        }
        if (!existing && *count >= APP_REGISTRY_MAX_ENTRIES && policy == REGISTRY_KEEP_SYSTEM &&
                manage_mode == APP_REGISTRY_MANAGE_MODE_RUNTIME) {
            ESP_LOGW(TAG, "registry full, skipping DATA app: %s", item->d_name);
            free(app_dir);
            continue;
        }
        esp_err_t err = parse_manifest(item->d_name, app_dir, manage_mode, false, &entry, NULL);
        free(app_dir);
        if (err == ESP_ERR_NO_MEM) {
            closedir(dir);
            return err;
        }
        if (err != ESP_OK) {
            continue;
        }
        // A valid DATA override reuses its SYSTEM slot, even at capacity.
        if (existing) {
            free_entry(existing);
            *existing = entry;
            continue;
        }
        err = append_entry(entries, count, &entry);
        if (err != ESP_OK) {
            free_entry(&entry);
            closedir(dir);
            return err;
        }
    }
    closedir(dir);
    return ESP_OK;
}

static esp_err_t reload_registry_locked(registry_capacity_policy_t policy)
{
    app_registry_owned_entry_t *entries = NULL;
    size_t count = 0;

    // Reserve SYSTEM IDs before scanning the writable root at index zero.
    esp_err_t err = ESP_OK;
    for (size_t i = 1; i < s_registry.root_count && err == ESP_OK; i++) {
        err = load_root(s_registry.roots[i], APP_REGISTRY_MANAGE_MODE_READONLY, &entries, &count, policy);
    }
    if (err == ESP_OK && s_registry.root_count > 0) {
        err = load_root(s_registry.roots[0], APP_REGISTRY_MANAGE_MODE_RUNTIME, &entries, &count, policy);
    }
    if (err != ESP_OK) {
        free_entries(entries, count);
        return err;
    }
    app_registry_owned_entry_t *old_entries = s_registry.entries;
    size_t old_count = s_registry.entry_count;
    s_registry.entries = entries;
    s_registry.entry_count = count;
    free_entries(old_entries, old_count);
    ESP_LOGI(TAG, "Reloaded registry with %u app(s)", (unsigned)count);
    return ESP_OK;
}

static void notify_registry_changed(void)
{
    app_registry_listener_t listeners[APP_REGISTRY_MAX_LISTENERS] = {0};

    xSemaphoreTake(s_registry.lock, portMAX_DELAY);
    memcpy(listeners, s_registry.listeners, sizeof(listeners));
    xSemaphoreGive(s_registry.lock);
    for (size_t i = 0; i < APP_REGISTRY_MAX_LISTENERS; i++) {
        if (listeners[i].callback) {
            listeners[i].callback(listeners[i].user_ctx);
        }
    }
}

static esp_err_t remove_directory_recursive(const char *path)
{
    DIR *dir = opendir(path);
    struct dirent *item;
    esp_err_t err = ESP_OK;

    if (!dir) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    while ((item = readdir(dir)) != NULL) {
        char *child;
        struct stat st = {0};

        if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0) {
            continue;
        }
        child = path_join_dup(path, item->d_name);
        if (!child) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        if (stat(child, &st) != 0) {
            err = ESP_FAIL;
        } else if (S_ISDIR(st.st_mode)) {
            err = remove_directory_recursive(child);
        } else if (remove(child) != 0) {
            err = ESP_FAIL;
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "remove app path failed: path=%s errno=%d", child, errno);
        }
        free(child);
        if (err != ESP_OK) {
            break;
        }
    }
    closedir(dir);
    if (err == ESP_OK && rmdir(path) != 0) {
        ESP_LOGE(TAG, "remove app directory failed: path=%s errno=%d", path, errno);
        err = ESP_FAIL;
    }
    return err;
}

void app_registry_deinit(void)
{
    for (size_t i = 0; i < s_registry.entry_count; ++i) {
        free_entry(&s_registry.entries[i]);
    }
    free(s_registry.entries);
    for (size_t i = 0; i < s_registry.root_count; ++i) {
        free(s_registry.roots[i]);
    }
    if (s_registry.lock) {
        vSemaphoreDelete(s_registry.lock);
    }
    memset(&s_registry, 0, sizeof(s_registry));
}

esp_err_t app_registry_init(void)
{
    if (s_registry.initialized) {
        return ESP_OK;
    }
    s_registry.lock = xSemaphoreCreateMutex();
    if (!s_registry.lock) {
        return ESP_ERR_NO_MEM;
    }
    s_registry.initialized = true;
    return ESP_OK;
}

esp_err_t app_registry_add_directory(const char *dir)
{
    char *copy;

    if (!dir || !dir[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_registry.initialized || !s_registry.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    for (size_t i = 0; i < s_registry.root_count; i++) {
        if (strcmp(s_registry.roots[i], dir) == 0) {
            xSemaphoreGive(s_registry.lock);
            return ESP_OK;
        }
    }
    if (s_registry.root_count >= APP_REGISTRY_MAX_ROOTS) {
        xSemaphoreGive(s_registry.lock);
        return ESP_ERR_INVALID_SIZE;
    }
    copy = strdup(dir);
    if (!copy) {
        xSemaphoreGive(s_registry.lock);
        return ESP_ERR_NO_MEM;
    }
    s_registry.roots[s_registry.root_count++] = copy;
    xSemaphoreGive(s_registry.lock);
    return ESP_OK;
}

esp_err_t app_registry_reload(void)
{
    esp_err_t err;

    if (!s_registry.initialized || !s_registry.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    err = reload_registry_locked(REGISTRY_KEEP_SYSTEM);
    xSemaphoreGive(s_registry.lock);
    if (err == ESP_OK) {
        notify_registry_changed();
    }
    return err;
}

esp_err_t app_registry_register_changed_cb(app_registry_changed_cb_t callback, void *user_ctx)
{
    size_t free_index = APP_REGISTRY_MAX_LISTENERS;

    if (!callback) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_registry.initialized || !s_registry.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    for (size_t i = 0; i < APP_REGISTRY_MAX_LISTENERS; i++) {
        if (s_registry.listeners[i].callback == callback && s_registry.listeners[i].user_ctx == user_ctx) {
            xSemaphoreGive(s_registry.lock);
            return ESP_OK;
        }
        if (!s_registry.listeners[i].callback && free_index == APP_REGISTRY_MAX_LISTENERS) {
            free_index = i;
        }
    }
    if (free_index == APP_REGISTRY_MAX_LISTENERS) {
        xSemaphoreGive(s_registry.lock);
        return ESP_ERR_NO_MEM;
    }
    s_registry.listeners[free_index] = (app_registry_listener_t) {
        .callback = callback, .user_ctx = user_ctx
    };
    xSemaphoreGive(s_registry.lock);
    return ESP_OK;
}

esp_err_t app_registry_foreach(app_registry_entry_cb_t callback, void *user_ctx)
{
    if (!callback) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_registry.initialized || !s_registry.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    for (size_t i = 0; i < s_registry.entry_count; i++) {
        const app_registry_owned_entry_t *entry = &s_registry.entries[i];
        app_registry_entry_t view = {
            .app_id = entry->app_id,
            .app_dir = entry->app_dir,
            .display_name = entry->display_name,
            .entry = entry->entry,
            .icon = entry->icon,
            .args_json = entry->args_json,
            .order = entry->order,
            .visible = entry->visible,
            .manage_mode = entry->manage_mode,
            .background = entry->background,
            .commands_json = entry->commands_json,
        };
        esp_err_t err = callback(&view, user_ctx);
        if (err != ESP_OK) {
            xSemaphoreGive(s_registry.lock);
            return err;
        }
    }
    xSemaphoreGive(s_registry.lock);
    return ESP_OK;
}

esp_err_t app_registry_publish(const char *app_id)
{
    app_registry_owned_entry_t entry = {0};
    char *app_dir = NULL;
    esp_err_t err;

    if (!app_registry_id_is_valid(app_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_registry.initialized || !s_registry.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_registry.root_count == 0) {
        xSemaphoreGive(s_registry.lock);
        return ESP_ERR_INVALID_STATE;
    }
    app_dir = path_join_dup(s_registry.roots[0], app_id);
    err = app_dir ? parse_manifest(app_id, app_dir, APP_REGISTRY_MANAGE_MODE_RUNTIME, false, &entry, NULL) : ESP_ERR_NO_MEM;
    free_entry(&entry);
    if (err == ESP_OK) {
        err = reload_registry_locked(REGISTRY_REQUIRE_ALL);
    }
    xSemaphoreGive(s_registry.lock);
    free(app_dir);
    if (err == ESP_OK) {
        notify_registry_changed();
    }
    return err;
}

esp_err_t app_registry_remove(const char *app_id)
{
    char *app_dir = NULL;
    esp_err_t err;

    if (!app_registry_id_is_valid(app_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_registry.initialized || !s_registry.lock) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_registry.root_count == 0) {
        xSemaphoreGive(s_registry.lock);
        return ESP_ERR_INVALID_STATE;
    }
    app_dir = path_join_dup(s_registry.roots[0], app_id);
    err = app_dir ? remove_directory_recursive(app_dir) : ESP_ERR_NO_MEM;
    if (err == ESP_ERR_NOT_FOUND) {
        for (size_t i = 0; i < s_registry.entry_count; i++) {
            if (strcmp(s_registry.entries[i].app_id, app_id) == 0 && s_registry.entries[i].manage_mode == APP_REGISTRY_MANAGE_MODE_READONLY) {
                err = ESP_ERR_INVALID_STATE;
                break;
            }
        }
    }
    if (err == ESP_OK) {
        err = reload_registry_locked(REGISTRY_KEEP_SYSTEM);
    }
    xSemaphoreGive(s_registry.lock);
    free(app_dir);
    if (err == ESP_OK) {
        notify_registry_changed();
    }
    return err;
}

esp_err_t app_registry_validate(const char *app_id, const char *directory)
{
    return app_registry_validate_details(app_id, directory, NULL);
}

esp_err_t app_registry_validate_details(const char *app_id, const char *directory, app_registry_validation_issue_t *issue)
{
    if (issue) {
        *issue = (app_registry_validation_issue_t) {
            0
        };
    }
    if (!app_registry_id_is_valid(app_id) || !directory) {
        return ESP_ERR_INVALID_ARG;
    }
    app_package_handle_t package = NULL;
    esp_err_t err = app_package_create(&(app_package_config_t) {
        .directory = directory
    }, &package);
    app_registry_owned_entry_t entry = {0};
    if (err != ESP_OK) {
        validation_issue(issue, "files", NULL,
                         err == ESP_ERR_INVALID_STATE ? "Complete all uploads and remove leftover staging files" :
                         err == ESP_ERR_INVALID_SIZE ? "Check the project file, size and path depth limits" :
                         err == ESP_ERR_NOT_FOUND ? "Start the project with app.begin and upload the complete package" :
                         "Check package filenames and byte limits with app.files");
    } else {
        err = parse_manifest(app_id, directory, APP_REGISTRY_MANAGE_MODE_RUNTIME, true, &entry, issue);
    }
    if (err == ESP_OK) {
        bool entry_found = false, icon_found = entry.icon == NULL;
        size_t prefix = strlen(directory) + 1;
        for (size_t i = 0; i < app_package_file_count(package); ++i) {
            const char *relative = app_package_file(package, i);
            if (!strcmp(entry.entry + prefix, relative)) {
                entry_found = true;
            }
            if (entry.icon && !strcmp(entry.icon + prefix, relative)) {
                icon_found = true;
            }
        }
        if (!entry_found || !icon_found) {
            validation_issue(issue, !entry_found ? "entry" : "icon", (!entry_found ? entry.entry : entry.icon) + prefix,
                             "Use the exact spelling and case of the uploaded file");
            err = ESP_ERR_INVALID_ARG;
        }
    }
    free_entry(&entry);
    app_package_delete(package);
    return err;
}

static esp_err_t directory_revision(const char *directory, char out[APP_PACKAGE_REVISION_SIZE])
{
    app_package_handle_t package = NULL;
    esp_err_t err = app_package_create(&(app_package_config_t) {
        .directory = directory
    }, &package);
    if (err == ESP_OK) {
        err = app_package_revision(package, out);
    }
    app_package_delete(package);
    return err;
}

esp_err_t app_registry_revision(const char *app_id, char out[APP_PACKAGE_REVISION_SIZE])
{
    if (!app_registry_id_is_valid(app_id) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_registry.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < s_registry.entry_count; ++i) {
        if (!strcmp(s_registry.entries[i].app_id, app_id)) {
            err = directory_revision(s_registry.entries[i].app_dir, out);
            break;
        }
    }
    xSemaphoreGive(s_registry.lock);
    return err;
}

static bool directory_id_alias(const char *root, const char *id)
{
    DIR *dir = opendir(root);
    if (!dir) {
        return false;
    }
    struct dirent *item;
    bool alias = false;
    while ((item = readdir(dir))) {
        if (!strcasecmp(item->d_name, id) && strcmp(item->d_name, id)) {
            alias = true;
            break;
        }
    }
    closedir(dir);
    return alias;
}

esp_err_t app_registry_install(const app_registry_install_config_t *config, app_registry_install_result_t *out)
{
    if (!config || !out || !config->source_directory || !app_registry_id_is_valid(config->app_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    esp_err_t err = app_registry_validate(config->app_id, config->source_directory);
    if (err != ESP_OK) {
        return err;
    }
    if (!s_registry.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_registry.lock, pdMS_TO_TICKS(APP_REGISTRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    char *target = NULL, *backup = NULL;
    bool had_target = false, moved_old = false, moved_new = false;
    struct stat st;
    if (!s_registry.root_count) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    if (directory_id_alias(s_registry.roots[0], config->app_id)) {
        err = ESP_ERR_INVALID_ARG;
        goto done;
    }
    target = path_join_dup(s_registry.roots[0], config->app_id);
    if (!target || asprintf(&backup, "%s/.%s.previous", s_registry.roots[0], config->app_id) < 0) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    if (!strcmp(target, config->source_directory) || !strncmp(config->source_directory, target, strlen(target))) {
        err = ESP_ERR_INVALID_ARG; goto done;
    }
    if (!stat(backup, &st)) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    had_target = !stat(target, &st);
    char revision[APP_PACKAGE_REVISION_SIZE];
    if (had_target != (config->expected_revision != NULL)) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    if (had_target) {
        err = directory_revision(target, revision);
        if (err == ESP_OK && strcmp(revision, config->expected_revision)) {
            err = ESP_ERR_INVALID_STATE;
        }
        if (err != ESP_OK) {
            goto done;
        }
    }
    err = directory_revision(config->source_directory, out->revision);
    if (err != ESP_OK) {
        goto done;
    }
    if (mkdir(s_registry.roots[0], 0775) && errno != EEXIST) {
        err = ESP_FAIL;
        goto done;
    }
    if (had_target) {
        if (rename(target, backup)) {
            err = ESP_FAIL;
            goto done;
        }
        moved_old = true;
    }
    if (rename(config->source_directory, target)) {
        err = ESP_FAIL;
        goto rollback;
    }
    moved_new = true;
    err = reload_registry_locked(REGISTRY_REQUIRE_ALL);
    if (err != ESP_OK) {
        goto rollback;
    }
    if (moved_old) {
        out->cleanup_pending = remove_directory_recursive(backup) != ESP_OK;
    }
    goto done;
rollback:
    if (moved_new && rename(target, config->source_directory)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (moved_old && rename(backup, target)) {
        err = ESP_ERR_INVALID_STATE;
    }
done:
    free(target); free(backup);
    xSemaphoreGive(s_registry.lock);
    if (err == ESP_OK) {
        notify_registry_changed();
    }
    return err;
}
