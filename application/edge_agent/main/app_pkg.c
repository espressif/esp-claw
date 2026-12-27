/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "sdkconfig.h"

#if CONFIG_APP_PKG
#include "app_pkg.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "app_package.h"
#include "claw_agent.h"
#include "claw_paths.h"
#include "claw_pkg.h"
#include "claw_pkg_http.h"
#include "claw_utils_file.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_pkg";

#define APP_PKG_PATH_LEN        160
#define APP_PKG_TREE_DEPTH      (APP_PACKAGE_MAX_DEPTH + 1)
#define APP_PKG_BACKUP_FMT      "%s/.%s.previous" // Same hidden backup name app_registry_install() uses
// Each file table entry carries its path plus fixed size, CRC and length fields.
#define APP_PKG_MAX_TABLE_BYTES (APP_PACKAGE_MAX_FILES * (APP_PACKAGE_MAX_PATH + 64))
#define APP_PKG_TOKEN_FIELD     "skills_lab_token"
#define APP_PKG_ACCOUNT_FIELD   "skills_lab_account"
#define APP_PKG_SAVE_ATTEMPTS   10
#define APP_PKG_SAVE_RETRY_MS   200
#define APP_PKG_SAVE_POLL_MS    50
#define APP_PKG_SAVE_TIMEOUT_MS 5000
#ifdef CONFIG_ESP_BOARD_NAME
#define APP_PKG_CLIENT_NAME "ESP-Claw " CONFIG_ESP_BOARD_NAME
#else
#define APP_PKG_CLIENT_NAME "ESP-Claw"
#endif

_Static_assert(APP_PACKAGE_REVISION_SIZE <= CLAW_PKG_REVISION_SIZE, "revision buffer too small");
_Static_assert(SKILLS_LAB_TOKEN_SIZE == CLAW_PKG_TOKEN_MAX_LEN + 1, "token setting size mismatch");
_Static_assert(SKILLS_LAB_ACCOUNT_SIZE == CLAW_PKG_ACCOUNT_SIZE, "account setting size mismatch");

// Writable and firmware roots of one package kind; apps is NULL for skills.
typedef struct {
    const char *root;
    const char *system_root;
    claw_app_service_handle_t apps;
} app_pkg_root_t;

struct app_pkg_t {
    app_pkg_root_t roots[CLAW_PKG_KIND_MAX];
    app_config_handle_t settings;
    claw_pkg_transport_t transport;
    claw_pkg_handle_t pkg;
};

/* --- Shared helpers --- */

static esp_err_t join(const char *root, const char *fmt, const char *id, char *out)
{
    int length = snprintf(out, APP_PKG_PATH_LEN, fmt, root, id);
    return length > 0 && length < APP_PKG_PATH_LEN ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static bool is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool path_filter(const char *path, void *ctx)
{
    (void)ctx;
    return app_package_path_valid(path);
}

static claw_pkg_presence_t presence(void *ctx, const char *id)
{
    const app_pkg_root_t *root = ctx;
    char path[APP_PKG_PATH_LEN];
    if (join(root->system_root, "%s/%s", id, path) == ESP_OK && is_dir(path)) {
        return CLAW_PKG_BUILTIN;
    }
    return join(root->root, "%s/%s", id, path) == ESP_OK && is_dir(path) ? CLAW_PKG_PRESENT : CLAW_PKG_ABSENT;
}

static esp_err_t list_packages(void *ctx, claw_pkg_visit_t visit, void *arg)
{
    const app_pkg_root_t *root = ctx;
    DIR *dir = opendir(root->root);
    if (!dir) {
        return is_dir(root->root) ? ESP_FAIL : ESP_OK; // No writable root yet means no packages.
    }
    // Hidden backups fail the id rule; firmware packages shadow same-named writable ones.
    for (struct dirent * entry; (entry = readdir(dir));) {
        if (claw_pkg_id_is_valid(entry->d_name) && presence(ctx, entry->d_name) == CLAW_PKG_PRESENT) {
            visit(arg, entry->d_name);
        }
    }
    closedir(dir);
    return ESP_OK;
}

static esp_err_t package_directory(void *ctx, const char *id, char *out, size_t size)
{
    const app_pkg_root_t *root = ctx;
    int length = snprintf(out, size, "%s/%s", root->root, id);
    return length > 0 && (size_t)length < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t staged_revision(void *ctx, const char *directory, char out[CLAW_PKG_REVISION_SIZE])
{
    (void)ctx;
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

static esp_err_t installed_revision(void *ctx, const char *id, char out[CLAW_PKG_REVISION_SIZE])
{
    const app_pkg_root_t *root = ctx;
    char path[APP_PKG_PATH_LEN];
    if (presence(ctx, id) != CLAW_PKG_PRESENT) {
        return ESP_ERR_NOT_FOUND;
    }
    ESP_RETURN_ON_ERROR(join(root->root, "%s/%s", id, path), TAG, "path too long");
    return staged_revision(ctx, path, out);
}

// A backup next to a live target is a finished commit whose cleanup failed; alone it is an interrupted one.
static esp_err_t recover(void *ctx, const char *id)
{
    const app_pkg_root_t *root = ctx;
    char target[APP_PKG_PATH_LEN], backup[APP_PKG_PATH_LEN];
    ESP_RETURN_ON_ERROR(join(root->root, "%s/%s", id, target), TAG, "path too long");
    ESP_RETURN_ON_ERROR(join(root->root, APP_PKG_BACKUP_FMT, id, backup), TAG, "path too long");
    if (!is_dir(backup)) {
        return ESP_OK;
    }
    if (is_dir(target)) {
        return claw_utils_file_remove_tree(backup, APP_PKG_TREE_DEPTH);
    }
    ESP_RETURN_ON_FALSE(rename(backup, target) == 0, ESP_FAIL, TAG, "Restore %s failed", id);
    return ESP_OK;
}

/* --- Apps: the App service checks running jobs and owns the registry swap --- */

static esp_err_t app_commit(void *ctx, const char *id, const char *directory, const char *expected)
{
    const app_pkg_root_t *root = ctx;
    ESP_RETURN_ON_ERROR(recover(ctx, id), TAG, "Settle App %s backup", id);
    const app_registry_install_config_t config = {
        .app_id = id, .source_directory = directory, .expected_revision = expected
    };
    app_registry_install_result_t result;
    esp_err_t err = claw_app_service_install(root->apps, &config, &result);
    if (err == CLAW_LUA_ERR_BUSY) {
        return ESP_ERR_NOT_FINISHED;
    }
    if (err == ESP_OK && result.cleanup_pending) {
        ESP_LOGW(TAG, "App %s backup cleanup pending", id);
    }
    return err;
}

static esp_err_t app_remove(void *ctx, const char *id)
{
    const app_pkg_root_t *root = ctx;
    esp_err_t err = claw_app_service_remove(root->apps, id, NULL);
    return err == CLAW_LUA_ERR_BUSY ? ESP_ERR_NOT_FINISHED : err;
}

/* --- Skills: swap the directory, then let the Agent validate and publish it --- */

static esp_err_t skill_result(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_TIMEOUT:
        return ESP_ERR_NOT_FINISHED; // Another registry mutation is running
    case ESP_ERR_INVALID_STATE:
        return ESP_FAIL; // Agent not ready; not a revision mismatch
    default:
        return err;
    }
}

static esp_err_t skill_commit(void *ctx, const char *id, const char *directory, const char *expected)
{
    const app_pkg_root_t *root = ctx;
    char target[APP_PKG_PATH_LEN], backup[APP_PKG_PATH_LEN], current[CLAW_PKG_REVISION_SIZE];
    ESP_RETURN_ON_ERROR(recover(ctx, id), TAG, "Settle skill %s backup", id);
    ESP_RETURN_ON_ERROR(join(root->root, "%s/%s", id, target), TAG, "path too long");
    ESP_RETURN_ON_ERROR(join(root->root, APP_PKG_BACKUP_FMT, id, backup), TAG, "path too long");
    esp_err_t err = installed_revision(ctx, id, current);
    bool present = err == ESP_OK;
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return err;
    }
    if (present != (expected != NULL) || (expected && strcmp(current, expected))) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_FALSE(!present || rename(target, backup) == 0, ESP_FAIL, TAG, "Back up skill %s", id);
    if (rename(directory, target) != 0) {
        ESP_LOGE(TAG, "Move skill %s into place failed", id);
        if (present && rename(backup, target) != 0) {
            ESP_LOGE(TAG, "Restore skill %s failed", id);
        }
        return ESP_FAIL;
    }
    err = claw_agent_skill_publish(id);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Publish skill %s failed: %s", id, esp_err_to_name(err));
        if (claw_utils_file_remove_tree(target, APP_PKG_TREE_DEPTH) != ESP_OK ||
                (present && rename(backup, target) != 0)) {
            ESP_LOGE(TAG, "Roll back skill %s failed", id);
        }
        (void)claw_agent_skills_reload();
        return skill_result(err);
    }
    if (present && claw_utils_file_remove_tree(backup, APP_PKG_TREE_DEPTH) != ESP_OK) {
        ESP_LOGW(TAG, "Skill %s backup cleanup pending", id);
    }
    return ESP_OK;
}

static esp_err_t skill_remove(void *ctx, const char *id)
{
    (void)ctx;
    return skill_result(claw_agent_skill_remove(id));
}

/* --- Credential --- */

static void delete_patch(cJSON *patch)
{
    char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(patch, APP_PKG_TOKEN_FIELD));
    if (token) {
        memset(token, 0, strlen(token));
    }
    cJSON_Delete(patch);
}

// Runs on the package worker; another settings operation in flight makes the store busy for a moment.
static esp_err_t save_credential(void *ctx, const char *token, const char *account)
{
    app_pkg_handle_t handle = ctx;
    esp_err_t err = ESP_ERR_INVALID_STATE;
    uint32_t operation = 0;
    for (int attempt = 0; attempt < APP_PKG_SAVE_ATTEMPTS && err == ESP_ERR_INVALID_STATE; ++attempt) {
        if (attempt) {
            vTaskDelay(pdMS_TO_TICKS(APP_PKG_SAVE_RETRY_MS));
        }
        cJSON *patch = cJSON_CreateObject();
        if (!patch || !cJSON_AddStringToObject(patch, APP_PKG_TOKEN_FIELD, token) ||
                !cJSON_AddStringToObject(patch, APP_PKG_ACCOUNT_FIELD, account)) {
            delete_patch(patch);
            return ESP_ERR_NO_MEM;
        }
        err = app_config_submit(handle->settings, patch, &operation, NULL);
        if (err != ESP_OK) {
            delete_patch(patch);
        }
    }
    if (err != ESP_OK) {
        return err;
    }

    // The config worker owns the patch and reports persistence when the operation finishes.
    const TickType_t started = xTaskGetTickCount();
    for (;;) {
        bool done;
        esp_err_t result;
        err = app_config_operation_result(handle->settings, operation, &done, &result);
        if (err != ESP_OK) {
            return err;
        }
        if (done) {
            return result;
        }
        if (xTaskGetTickCount() - started >= pdMS_TO_TICKS(APP_PKG_SAVE_TIMEOUT_MS)) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(APP_PKG_SAVE_POLL_MS));
    }
}

esp_err_t app_pkg_apply_credential(app_pkg_handle_t handle, const skills_lab_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid args");
    return claw_pkg_set_credential(handle->pkg, settings->skills_lab_token, settings->skills_lab_account);
}

esp_err_t app_pkg_remove_app(app_pkg_handle_t handle, const char *app_id)
{
    ESP_RETURN_ON_FALSE(handle && app_id && app_id[0], ESP_ERR_INVALID_ARG, TAG, "invalid args");
    uint32_t job = 0;
    return claw_pkg_remove(handle->pkg, CLAW_PKG_KIND_APP, app_id, &job);
}

/* --- Service --- */

static esp_err_t data_free_space(void *ctx, uint64_t *free_bytes)
{
    (void)ctx;
    uint64_t total = 0;
    return claw_paths_get_space(CLAW_PATH_DATA, &total, free_bytes);
}

static claw_pkg_installer_t installer(app_pkg_root_t *root, bool is_app)
{
    return (claw_pkg_installer_t) {
        .limits = {
            .max_files = APP_PACKAGE_MAX_FILES,
            .max_file_bytes = APP_PACKAGE_MAX_FILE_BYTES,
            .max_total_bytes = APP_PACKAGE_MAX_BYTES,
            .max_table_bytes = APP_PKG_MAX_TABLE_BYTES,
        },
        .path_filter = path_filter,
        .presence = presence,
        .installed_revision = installed_revision,
        .staged_revision = staged_revision,
        .commit = is_app ? app_commit : skill_commit,
        .remove = is_app ? app_remove : skill_remove,
        .recover = recover,
        .list = list_packages,
        .directory = package_directory,
        .ctx = root,
    };
}

esp_err_t app_pkg_create(const app_pkg_config_t *config, app_pkg_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && config->server_url && config->data_dir && config->cache_dir && config->apps &&
                        config->apps_root && config->system_apps_root && config->skills_root &&
                        config->system_skills_root && config->settings && config->credential && ret_handle,
                        ESP_ERR_INVALID_ARG, TAG, "invalid config");
    *ret_handle = NULL;
    app_pkg_handle_t handle = calloc(1, sizeof(*handle));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory");
    handle->roots[CLAW_PKG_KIND_APP] = (app_pkg_root_t) {
        .root = config->apps_root, .system_root = config->system_apps_root, .apps = config->apps
    };
    handle->roots[CLAW_PKG_KIND_SKILL] = (app_pkg_root_t) {
        .root = config->skills_root, .system_root = config->system_skills_root
    };
    handle->settings = config->settings;
    esp_err_t err = claw_pkg_http_create(&handle->transport);
    if (err == ESP_OK) {
        claw_pkg_config_t pkg = CLAW_PKG_DEFAULT_CONFIG();
        pkg.server_url = config->server_url;
        pkg.data_dir = config->data_dir;
        pkg.cache_dir = config->cache_dir;
        pkg.transport = handle->transport;
        pkg.installers[CLAW_PKG_KIND_APP] = installer(&handle->roots[CLAW_PKG_KIND_APP], true);
        pkg.installers[CLAW_PKG_KIND_SKILL] = installer(&handle->roots[CLAW_PKG_KIND_SKILL], false);
        pkg.free_space = data_free_space;
        pkg.client_name = APP_PKG_CLIENT_NAME;
        pkg.token = config->credential->skills_lab_token;
        pkg.account = config->credential->skills_lab_account;
        pkg.save_credential = save_credential;
        pkg.credential_ctx = handle;
        err = claw_pkg_create(&pkg, &handle->pkg);
    }
    if (err != ESP_OK) {
        claw_pkg_http_delete(&handle->transport);
        free(handle);
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}

claw_service_ref_handle_t app_pkg_get_ref(app_pkg_handle_t handle)
{
    return handle ? claw_pkg_get_ref(handle->pkg) : NULL;
}

esp_err_t app_pkg_stop(app_pkg_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "handle is NULL");
    return claw_pkg_stop(handle->pkg, timeout_ms);
}

esp_err_t app_pkg_delete(app_pkg_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "handle is NULL");
    ESP_RETURN_ON_ERROR(claw_pkg_delete(handle->pkg), TAG, "Delete package manager");
    handle->pkg = NULL;
    claw_pkg_http_delete(&handle->transport);
    free(handle);
    return ESP_OK;
}
#endif
