/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>

#include "wifi_settings.h"
#include "time_settings.h"
#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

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
 * @brief Create an application configuration manager
 *
 *        Opens the backing NVS store and loads initial component state.
 *
 * @param[in]  options  Creation options, copied by the object
 * @param[out] out      Created configuration handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  options or out is NULL, or provider count exceeds limit
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from settings store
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
 * @brief Read a single raw string field value from a component's persisted settings
 *
 *        Returns the unmasked stored value (including SETTINGS_SECRET fields) without requiring the caller
 *        to depend on the component's concrete settings struct header.
 *
 * @param[in]  handle     Configuration handle
 * @param[in]  component  Component schema ID
 * @param[in]  field      Field name within the component schema
 * @param[out] out        Destination buffer for the NUL-terminated field value
 * @param[in]  capacity   Size of out in bytes; must exceed the field string length
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   Invalid arguments or unknown component
 *       - ESP_ERR_NOT_FOUND     Field does not exist in component schema
 *       - ESP_ERR_INVALID_SIZE  Field value does not fit in out
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - Others                Error from settings store or schema load
 */
esp_err_t app_config_read_field(app_config_handle_t handle, const char *component, const char *field,
                                char *out, size_t capacity);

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
 * @brief Live settings whose resources must be prepared before saving and published only after saving
 *
 *        The worker calls finish exactly once after successful preparation. Failure must leave the
 *        live configuration intact. The status callback runs under the settings lock and must not block.
 */
typedef struct {
    esp_err_t (*prepare)(const void *next, void **change); /*!< Validate and transfer an owned candidate on success. */
    esp_err_t (*finish)(void *change, bool apply);         /*!< Consume the candidate, discarding it if apply is false. */
    esp_err_t (*status)(void);                             /*!< Report fallback from the configured value. */
} app_config_staged_ops_t;

/**
 * @brief Bind staged settings callbacks instead of a live apply callback
 *
 * @param[in] handle     Configuration handle
 * @param[in] component  Component schema ID
 * @param[in] ops        Non-NULL callback table with static lifetime
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Missing handle, component or callback
 */
esp_err_t app_config_bind_staged(app_config_handle_t handle, const char *component, const app_config_staged_ops_t *ops);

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

/**
 * @brief Query the result of a submitted configuration operation
 *
 * @param[in]  handle     Configuration handle
 * @param[in]  operation  Non-zero operation ID returned by app_config_submit()
 * @param[out] done       True once the operation finished
 * @param[out] result     ESP_OK while pending or on success, otherwise the apply error of the failing component
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, done or result is NULL, or operation is 0
 *       - ESP_ERR_NOT_FOUND    operation does not match the latest operation
 */
esp_err_t app_config_operation_result(app_config_handle_t handle, uint32_t operation, bool *done, esp_err_t *result);

#ifdef __cplusplus
}
#endif
