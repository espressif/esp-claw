/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "wifi_settings.h"
#include "time_settings.h"
#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Runtime configuration format version string
 */
#define APP_CONFIG_RUNTIME_FORMAT "2"

/**
 * @brief Maximum string field buffer length in bytes, including NUL terminator
 */
#define APP_CONFIG_STR_LEN 320

/**
 * @brief Application configuration manager handle
 *
 *        The application owns this object, its on-demand management worker, and its NVS handle.
 */
typedef struct app_config_t *app_config_handle_t;

/**
 * @brief Live configuration apply callback
 *
 *        Invoked on the configuration worker thread when a bound component changes.
 *
 * @param[in] next      Candidate component settings struct to apply
 * @param[in] previous  Previously active component settings struct
 * @param[in] ctx       User context passed to app_config_bind()
 *
 * @return
 *       - ESP_OK                 Applied live
 *       - ESP_ERR_NOT_SUPPORTED  Saved but not applied live because the owning service is not running
 *       - Others                 Apply failed; caller rolls back to previous
 */
typedef esp_err_t (*app_config_apply_fn)(const void *next, const void *previous, void *ctx);

/**
 * @brief Configuration manager creation options
 */
typedef struct {
    void (*on_inconsistent)(const char *component, void *ctx); /*!< Optional callback invoked when rollback fails
                                                                    and component state may be inconsistent */
    void *ctx;                                                 /*!< Borrowed user context passed to on_inconsistent */
} app_config_options_t;

/**
 * @brief Legacy configuration migration snapshot
 */
typedef struct {
    char runtime_format[8];                                       /*!< Stored runtime format version string */
    char enabled_cap_groups[320], llm_visible_cap_groups[320];    /*!< Legacy enabled and LLM-visible capability group strings */
    bool enabled_cap_groups_present, llm_visible_cap_groups_present; /*!< Whether each legacy capability group key exists */
} app_config_migration_t;

/**
 * @brief Create an application configuration manager
 *
 *        Opens the backing NVS store, initializes the format version if absent, and loads initial component state.
 *
 * @param[in]  options  Creation options, copied by the object
 * @param[out] out      Created configuration handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  options or out is NULL, or provider count exceeds limit
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from settings store or format initialization
 */
esp_err_t app_config_create(const app_config_options_t *options, app_config_handle_t *out);

/**
 * @brief Delete an application configuration manager
 *
 *        Stops accepting new operations and waits for any active worker task to exit before releasing resources.
 *
 * @param[in] handle      Configuration handle
 * @param[in] timeout_ms  Maximum time to wait for an active worker to exit, in milliseconds
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Active worker did not exit before timeout_ms
 */
esp_err_t app_config_delete(app_config_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Read the current settings struct for a component
 *
 * @param[in]  handle     Configuration handle
 * @param[in]  component  Component schema ID
 * @param[out] out        Destination buffer for the component settings struct
 * @param[in]  size       Size of out in bytes; must match the component schema size
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL, component is unknown, or size mismatches schema
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from settings store or schema load
 */
esp_err_t app_config_read(app_config_handle_t handle, const char *component, void *out, size_t size);

/**
 * @brief Bind a live apply callback to a component
 *
 *        Only bound components apply live; a bound runtime component counts as available.
 *
 * @note ctx is borrowed until app_config_delete(), and apply runs on the configuration worker.
 *
 * @param[in] handle     Configuration handle
 * @param[in] component  Component schema ID
 * @param[in] apply      Apply callback, or NULL to unbind
 * @param[in] ctx        Borrowed user context passed to apply
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL or component is unknown
 */
esp_err_t app_config_bind(app_config_handle_t handle, const char *component, app_config_apply_fn apply, void *ctx);

/**
 * @brief Read the stored runtime configuration format version
 *
 *        Writes "invalid" and returns ESP_OK if the stored NVS value has a type or length mismatch.
 *
 * @param[in]  handle  Configuration handle
 * @param[out] out     Output buffer for the format string
 * @param[in]  size    Size of out in bytes; must be at least 8
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL, or size is less than 8
 *       - Others               Error from settings store
 */
esp_err_t app_config_get_format(app_config_handle_t handle, char *out, size_t size);

/**
 * @brief Update whether runtime services are ready for live configuration apply
 *
 *        Clears the initial booting state and refreshes per-component availability and active revisions.
 *
 * @param[in] handle  Configuration handle
 * @param[in] ready   True when runtime services are started and ready
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 */
esp_err_t app_config_set_runtime_ready(app_config_handle_t handle, bool ready);

/**
 * @brief Load legacy capability group keys and format version for migration
 *
 * @param[in]  handle  Configuration handle
 * @param[out] out     Migration snapshot populated from storage
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 *       - Others               Error from settings store
 */
esp_err_t app_config_load_migration(app_config_handle_t handle, app_config_migration_t *out);

/**
 * @brief Export configuration values and metadata as JSON
 *
 *        Filtered reads allocate only one component value at a time. Secret fields are masked.
 *        The output includes `_meta` with component revisions and status.
 *
 * @note The caller owns *out and must free it with cJSON_Delete().
 *
 * @param[in]  handle  Configuration handle
 * @param[in]  groups  Optional comma-separated group or component ID filter; NULL includes all when fields is NULL
 * @param[in]  fields  Optional comma-separated field name filter; NULL includes all fields of selected components
 * @param[out] out     Allocated cJSON object on success, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from app_config_get_format()
 */
esp_err_t app_config_get_json(app_config_handle_t handle, const char *groups, const char *fields, cJSON **out);

/**
 * @brief Validate and asynchronously submit a configuration patch
 *
 *        Optional `_revisions` maps component IDs to expected revisions. A batch is executed as a sequence of
 *        component transactions, not an all-component atomic transaction.
 *
 * @note patch ownership transfers to the manager only when this function returns ESP_OK.
 *
 * @param[in]  handle     Configuration handle
 * @param[in]  patch      cJSON object containing fields to update
 * @param[out] operation  Assigned non-zero operation ID on success
 * @param[out] message    Optional pointer receiving a static diagnostic message on validation failure; may be NULL
 *
 * @return
 *       - ESP_OK                 Patch accepted and worker started
 *       - ESP_ERR_INVALID_ARG    Invalid arguments, unknown field, duplicate key, or invalid patch value
 *       - ESP_ERR_INVALID_STATE  Manager is busy, booting, stopping, revision mismatch, or revision overflow
 *       - ESP_ERR_NO_MEM         Out of memory or worker task creation failed
 *       - Others                 Error from settings store or schema validation
 */
esp_err_t app_config_submit(app_config_handle_t handle, cJSON *patch, uint32_t *operation, const char **message);

/**
 * @brief Query the status of a submitted configuration operation as JSON
 *
 * @note The caller owns *out and must free it with cJSON_Delete().
 *
 * @param[in]  handle     Configuration handle
 * @param[in]  operation  Operation ID returned by app_config_submit(), or 0 for the latest operation
 * @param[out] out        Allocated cJSON status object on success, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 *       - ESP_ERR_NOT_FOUND    operation is non-zero and does not match the latest operation
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t app_config_operation_json(app_config_handle_t handle, uint32_t operation, cJSON **out);

#ifdef __cplusplus
}
#endif
