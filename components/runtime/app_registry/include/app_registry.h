/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "app_package.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_REGISTRY_ID_MAX_LEN 63
#define APP_REGISTRY_LAUNCHER_TITLE_BYTES 40
#define APP_REGISTRY_LAUNCHER_ARGS_BYTES 384
#define APP_REGISTRY_EXEC_PATH_BYTES 256

typedef enum {
    APP_REGISTRY_MANAGE_MODE_READONLY = 0,
    APP_REGISTRY_MANAGE_MODE_RUNTIME,
} app_registry_manage_mode_t;

typedef struct {
    const char *app_id;
    const char *app_dir;
    const char *display_name;
    const char *entry;
    const char *icon;
    const char *args_json;
    int order;
    bool visible;
    app_registry_manage_mode_t manage_mode;
    bool background;
    const char *commands_json; // Optional manifest permissions, borrowed during foreach.
} app_registry_entry_t;

typedef esp_err_t (*app_registry_entry_cb_t)(const app_registry_entry_t *entry, void *user_ctx);
typedef void (*app_registry_changed_cb_t)(void *user_ctx);

esp_err_t app_registry_init(void);
// Quiesce Lua, CLI and System UI users first. Does not remove persisted packages.
void app_registry_deinit(void);
/* Add writable DATA root first, then read-only SYSTEM roots. */
esp_err_t app_registry_add_directory(const char *dir);
esp_err_t app_registry_reload(void);
/* Registry change callbacks run after the registry lock is released. */
esp_err_t app_registry_register_changed_cb(app_registry_changed_cb_t callback, void *user_ctx);
esp_err_t app_registry_foreach(app_registry_entry_cb_t callback, void *user_ctx);
esp_err_t app_registry_publish(const char *app_id);
esp_err_t app_registry_remove(const char *app_id);
// Validate a staged complete package without registering or executing it.
esp_err_t app_registry_validate(const char *app_id, const char *directory);
typedef struct {
    const char *field; // Static manifest field name, or "files" for the package tree.
    const char *message; // Static description of the failed check.
    char *path; // Optional package-relative path. Caller frees with free().
} app_registry_validation_issue_t;
esp_err_t app_registry_validate_details(const char *app_id, const char *directory,
                                        app_registry_validation_issue_t *issue);
esp_err_t app_registry_revision(const char *app_id, char out[APP_PACKAGE_REVISION_SIZE]);
typedef struct {
    const char *app_id;
    const char *source_directory; // Complete staging directory on the DATA filesystem.
    const char *expected_revision; // NULL creates only; otherwise replaces exactly this DATA revision.
} app_registry_install_config_t;
typedef struct {
    char revision[APP_PACKAGE_REVISION_SIZE];
    bool cleanup_pending;
} app_registry_install_result_t;
// Rename-based commit under the registry lock. Ordinary errors restore the old
// package; an interrupted commit leaves hidden .<id>.previous for recovery.
esp_err_t app_registry_install(const app_registry_install_config_t *config, app_registry_install_result_t *out);
bool app_registry_id_is_valid(const char *app_id);

#ifdef __cplusplus
}
#endif
