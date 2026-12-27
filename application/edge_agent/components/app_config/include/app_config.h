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
 * @brief Look up a field marked SETTINGS_LUA_PUBLIC (and never SETTINGS_SECRET) on an available provider
 *
 * @param[in]  field          Field name
 * @param[out] out_component  Optional pointer receiving the owning component schema ID
 *
 * @return Field descriptor if public and available on the current build, or NULL otherwise
 */
const settings_field_t *app_config_find_public_field(const char *field, const char **out_component);

/**
 * @brief Read the current raw value of a SETTINGS_LUA_PUBLIC field on an available provider
 *
 * @param[in]  handle    Configuration handle
 * @param[in]  field     Field name
 * @param[out] out       Destination buffer for the NUL-terminated raw value
 * @param[in]  capacity  Size of out in bytes
 *
 * @return ESP_OK, ESP_ERR_NOT_FOUND when missing, unavailable, or non-public, or a storage/size error
 */
esp_err_t app_config_read_public_field(app_config_handle_t handle, const char *field, char *out, size_t capacity);

/**
 * @brief Iterate over every SETTINGS_LUA_PUBLIC field on available providers and its current value
 *
 * @param[in] handle  Configuration handle
 * @param[in] cb      Callback invoked once per public field
 * @param[in] arg     Borrowed user context passed to cb
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG on NULL handle/cb, or storage/allocation error
 */
esp_err_t app_config_foreach_public(app_config_handle_t handle,
                                    void (*cb)(const settings_field_t *field, const char *value, void *arg),
                                    void *arg);

/**
 * @brief Iterate over metadata descriptors of every SETTINGS_LUA_PUBLIC field on available providers
 *
 * @param[in] cb   Callback invoked once per public field descriptor
 * @param[in] arg  Borrowed user context passed to cb
 */
void app_config_foreach_public_schema(void (*cb)(const settings_field_t *field, void *arg), void *arg);

/**
 * @brief Component binding callbacks for live or two-phase transactional settings updates
 *
 *        Simple components set only `apply`. Transactional components set `prepare` and `finish`
 *        instead (mutually exclusive with `apply`): `prepare` validates/stages before NVS save,
 *        and `finish` runs exactly once after NVS save with `committed` indicating durability.
 *        Readers stay isolated on the previous revision while `finish` runs; when repairing a
 *        corrupt record, `previous` is zero-initialized and concurrent reads keep returning the
 *        original load error until commit or rollback finishes. Optional `status` runs under the
 *        manager lock and must not block.
 */
typedef struct {
    app_config_apply_fn apply;                                                                             /*!< Single-phase live apply callback */
    esp_err_t (*prepare)(const void *next, const void *previous, void **tx, void *ctx);                    /*!< Prepare before saving; transfer owned tx on ESP_OK */
    esp_err_t (*finish)(void *tx, bool committed, const void *next, const void *previous, void *ctx);      /*!< Commit or discard tx after NVS save */
    esp_err_t (*status)(void *ctx);                                                                        /*!< Optional non-blocking runtime fallback probe */
} app_config_ops_t;

/**
 * @brief Bind or unbind live/transactional callbacks for a component
 *
 * @note ops is copied by the manager; ctx is borrowed until unbinding or app_config_delete().
 *       Passing ops == NULL unbinds the component.
 *
 * @param[in] handle     Configuration handle
 * @param[in] component  Component schema ID
 * @param[in] ops        Callback table to copy, or NULL to unbind
 * @param[in] ctx        Borrowed user context passed to callbacks
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  Invalid handle, unknown component, or malformed ops table
 */
esp_err_t app_config_bind(app_config_handle_t handle, const char *component,
                          const app_config_ops_t *ops, void *ctx);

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
