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

/**
 * @brief Maximum byte length of an App identifier, excluding NUL
 */
#define APP_REGISTRY_ID_MAX_LEN 63

/**
 * @brief Maximum number of registered Apps across DATA and SYSTEM, including hidden Apps
 */
#define APP_REGISTRY_MAX_ENTRIES 64

/**
 * @brief Maximum byte capacity of a visible Launcher display title, including NUL
 */
#define APP_REGISTRY_LAUNCHER_TITLE_BYTES 40

/**
 * @brief Maximum byte capacity of serialized default Launcher arguments JSON, including NUL
 */
#define APP_REGISTRY_LAUNCHER_ARGS_BYTES 384

/**
 * @brief Maximum byte capacity of an App entry or icon filesystem path, including NUL
 */
#define APP_REGISTRY_EXEC_PATH_BYTES 256

/**
 * @brief Mutability mode of a registered App package
 */
typedef enum {
    APP_REGISTRY_MANAGE_MODE_READONLY = 0, /*!< Firmware-baked App from a read-only SYSTEM root */
    APP_REGISTRY_MANAGE_MODE_RUNTIME,      /*!< Mutable App installed under the writable DATA root */
} app_registry_manage_mode_t;

/**
 * @brief Borrowed metadata view of a registered App entry
 */
typedef struct {
    const char *app_id;                      /*!< Unique App identifier */
    const char *app_dir;                     /*!< Absolute path to the App package directory */
    const char *display_name;                /*!< Display title shown in Launcher */
    const char *entry;                       /*!< Absolute path to the Lua entry script */
    const char *icon;                        /*!< Optional absolute path to JPEG icon, or NULL */
    const char *args_json;                   /*!< Default arguments JSON object string */
    int order;                               /*!< Launcher sort order */
    bool visible;                            /*!< Whether the App appears in the Launcher */
    app_registry_manage_mode_t manage_mode;  /*!< Runtime-mutable or read-only storage origin */
    bool background;                         /*!< true for background Apps, false for foreground Apps */
    const char *commands_json;               /*!< Optional manifest command permissions JSON, borrowed during foreach */
} app_registry_entry_t;

/**
 * @brief Visitor callback invoked for each registered App in app_registry_foreach()
 *
 * @param[in] entry     Borrowed App metadata view valid only during the callback
 * @param[in] user_ctx  Caller context passed to app_registry_foreach()
 *
 * @return ESP_OK to continue iteration, or any non-OK error code to stop early and propagate it
 */
typedef esp_err_t (*app_registry_entry_cb_t)(const app_registry_entry_t *entry, void *user_ctx);

/**
 * @brief Notification callback invoked after the App registry contents change
 *
 * @param[in] user_ctx  Caller context passed to app_registry_register_changed_cb()
 */
typedef void (*app_registry_changed_cb_t)(void *user_ctx);

/**
 * @brief Initialize the global App registry
 *
 * @return
 *       - ESP_OK          On success, or already initialized
 *       - ESP_ERR_NO_MEM  Failed to create the registry mutex
 */
esp_err_t app_registry_init(void);

/**
 * @brief Deinitialize the global App registry and free cached entries
 *
 *        Persisted packages on storage are not removed.
 *
 * @note Quiesce Lua, CLI, and System UI users before calling.
 */
void app_registry_deinit(void);

/**
 * @brief Register an Apps search root directory
 *
 *        Add the writable DATA root first (runtime-mutable), followed by read-only SYSTEM roots.
 *        Earlier roots take precedence when App identifiers collide. Duplicate paths are ignored.
 *
 * @param[in] dir  Non-empty filesystem path to an Apps root directory
 *
 * @return
 *       - ESP_OK                 On success, or dir is already registered
 *       - ESP_ERR_INVALID_ARG    dir is NULL or empty
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_INVALID_SIZE   Maximum root count (4) reached
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t app_registry_add_directory(const char *dir);

/**
 * @brief Rescan all registered root directories and notify listeners on success
 *
 *        If storage exceeds APP_REGISTRY_MAX_ENTRIES, retain SYSTEM Apps and skip
 *        excess DATA entries without deleting their files. Duplicate IDs still use
 *        root precedence. Publishing and installing new Apps enforce the limit strictly.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_INVALID_SIZE   SYSTEM Apps alone exceed the registry capacity
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Failed to open a root directory (other than ENOENT)
 */
esp_err_t app_registry_reload(void);

/**
 * @brief Register a callback notified after registry reload, publish, install, or remove
 *
 *        Callbacks are invoked after the registry lock is released. Duplicate (callback, user_ctx)
 *        pairs are ignored.
 *
 * @param[in] callback  Change notification callback
 * @param[in] user_ctx  Caller context passed to callback
 *
 * @return
 *       - ESP_OK                 On success, or listener already registered
 *       - ESP_ERR_INVALID_ARG    callback is NULL
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_NO_MEM         Maximum listener count (4) reached
 */
esp_err_t app_registry_register_changed_cb(app_registry_changed_cb_t callback, void *user_ctx);

/**
 * @brief Iterate over all currently registered Apps under the registry lock
 *
 * @param[in] callback  Visitor invoked for each entry
 * @param[in] user_ctx  Caller context passed to callback
 *
 * @return
 *       - ESP_OK                 All entries visited
 *       - ESP_ERR_INVALID_ARG    callback is NULL
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - Others                 First non-OK error returned by callback
 */
esp_err_t app_registry_foreach(app_registry_entry_cb_t callback, void *user_ctx);

/**
 * @brief Validate a DATA root App directory, reload the registry, and notify listeners
 *
 * @param[in] app_id  Valid App identifier located under the first (writable DATA) root
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    app_id is invalid or launcher.json failed validation
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized or has no registered roots
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_NOT_FOUND      launcher.json or referenced entry script is missing
 *       - ESP_ERR_INVALID_SIZE   Manifest or registry entry limit exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem read error
 */
esp_err_t app_registry_publish(const char *app_id);

/**
 * @brief Delete a runtime App directory from the writable DATA root, reload, and notify listeners
 *
 * @param[in] app_id  Valid App identifier
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    app_id is invalid
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized, has no roots, or App is read-only
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_NOT_FOUND      App does not exist in the writable DATA root
 *       - ESP_ERR_INVALID_SIZE   Registry capacity exceeded during reload
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem removal or reload error
 */
esp_err_t app_registry_remove(const char *app_id);

/**
 * @brief Validate a staged complete App package without registering or executing it
 *
 * @param[in] app_id     Valid App identifier expected in launcher.json
 * @param[in] directory  Filesystem path to the staged package directory
 *
 * @return
 *       - ESP_OK                 Package is valid
 *       - ESP_ERR_INVALID_ARG    app_id, directory, package filenames, or manifest fields are invalid
 *       - ESP_ERR_NOT_FOUND      Directory, launcher.json, entry script, or declared icon is missing
 *       - ESP_ERR_INVALID_STATE  Leftover staging files found in directory
 *       - ESP_ERR_INVALID_SIZE   Package tree or manifest Launcher byte limits exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem read error
 */
esp_err_t app_registry_validate(const char *app_id, const char *directory);

/**
 * @brief Diagnostic details for the first validation failure found in an App package
 */
typedef struct {
    const char *field;   /*!< Static manifest field name, "files" for tree errors, or NULL */
    const char *message; /*!< Static human-readable description of the failed check */
    char *path;          /*!< Optional package-relative path; caller must release with free() */
} app_registry_validation_issue_t;

/**
 * @brief Validate a staged complete App package and optionally return failure details
 *
 * @param[in]  app_id     Valid App identifier expected in launcher.json
 * @param[in]  directory  Filesystem path to the staged package directory
 * @param[out] issue      Optional failure detail struct zeroed on entry; free issue->path with free() if non-NULL
 *
 * @return
 *       - ESP_OK                 Package is valid
 *       - ESP_ERR_INVALID_ARG    app_id, directory, package filenames, or manifest fields are invalid
 *       - ESP_ERR_NOT_FOUND      Directory, launcher.json, entry script, or declared icon is missing
 *       - ESP_ERR_INVALID_STATE  Leftover staging files found in directory
 *       - ESP_ERR_INVALID_SIZE   Package tree or manifest Launcher byte limits exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem read error
 */
esp_err_t app_registry_validate_details(const char *app_id, const char *directory,
                                        app_registry_validation_issue_t *issue);

/**
 * @brief Compute the package revision hash of a currently registered App
 *
 * @param[in]  app_id  Valid App identifier
 * @param[out] out     Output buffer receiving the 8-character hex revision and NUL terminator
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    app_id is invalid, out is NULL, or package paths are invalid
 *       - ESP_ERR_INVALID_STATE  Registry is not initialized or staging files exist in the package
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_NOT_FOUND      app_id is not registered or directory is missing
 *       - ESP_ERR_INVALID_SIZE   Package file/size/depth limits exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Failed to read package files
 */
esp_err_t app_registry_revision(const char *app_id, char out[APP_PACKAGE_REVISION_SIZE]);

/**
 * @brief Configuration for installing or replacing an App package
 */
typedef struct {
    const char *app_id;            /*!< Valid App identifier */
    const char *source_directory;  /*!< Complete staging directory on the DATA filesystem */
    const char *expected_revision; /*!< NULL to create a new DATA App; otherwise must match the existing DATA revision */
} app_registry_install_config_t;

/**
 * @brief Result returned by app_registry_install()
 */
typedef struct {
    char revision[APP_PACKAGE_REVISION_SIZE]; /*!< Computed revision hash of the installed package */
    bool cleanup_pending;                     /*!< true if deleting the old backup directory failed after commit */
} app_registry_install_result_t;

/**
 * @brief Commit a validated staging directory into the writable DATA root via rename
 *
 *        Executes under the registry lock and notifies change listeners on success. Ordinary
 *        errors restore the previous package; an interrupted commit leaves a hidden
 *        ".<id>.previous" backup directory for recovery.
 *
 * @param[in]  config  Installation configuration
 * @param[out] out     Installation result (zeroed on entry)
 *
 * @return
 *       - ESP_OK                 Package installed and registry reloaded
 *       - ESP_ERR_INVALID_ARG    Invalid config/out, validation error, case-alias collision, or source inside target
 *       - ESP_ERR_INVALID_STATE  Registry not initialized, no roots, leftover ".<id>.previous" backup,
 *                                create/replace revision mismatch, or rollback failed
 *       - ESP_ERR_TIMEOUT        Timed out acquiring the registry lock
 *       - ESP_ERR_NOT_FOUND      Source directory or required manifest file missing
 *       - ESP_ERR_INVALID_SIZE   Package or registry limits exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem mkdir/rename/read error
 */
esp_err_t app_registry_install(const app_registry_install_config_t *config, app_registry_install_result_t *out);

/**
 * @brief Check whether a string is a valid App identifier
 *
 * @param[in] app_id  Candidate NUL-terminated identifier; NULL returns false
 *
 * @return
 *       - true   app_id is 1..APP_REGISTRY_ID_MAX_LEN bytes matching [A-Za-z0-9_-]
 *       - false  app_id is NULL, empty, too long, or contains disallowed characters
 */
bool app_registry_id_is_valid(const char *app_id);

#ifdef __cplusplus
}
#endif
