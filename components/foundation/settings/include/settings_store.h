/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Persistent settings store handle
 *
 *        Each handle owns one opened NVS namespace where records are stored as single NVS values.
 */
typedef struct settings_store_t *settings_store_handle_t;

/**
 * @brief Configuration for opening a settings store
 */
typedef struct {
    const char *namespace_name; /*!< Non-empty NVS namespace name, at most 15 bytes */
} settings_store_config_t;

/**
 * @brief Create a settings store backed by a read-write NVS namespace
 *
 * @param[in]  config  Store configuration
 * @param[out] out     Created settings store handle, set to NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, config->namespace_name, or out is NULL, or namespace_name is empty or > 15 bytes
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from nvs_open()
 */
esp_err_t settings_store_create(const settings_store_config_t *config, settings_store_handle_t *out);

/**
 * @brief Close the NVS namespace and delete a settings store
 *
 * @param[in] handle  Settings store handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 */
esp_err_t settings_store_delete(settings_store_handle_t handle);

/**
 * @brief Read a string key from NVS, copying a fallback when the key is absent
 *
 * @param[in]  handle    Settings store handle
 * @param[in]  key       NVS key name
 * @param[out] buf       Destination buffer for the NUL-terminated string
 * @param[in]  size      Size of buf in bytes (must be non-zero)
 * @param[in]  fallback  Fallback string copied when key is not found; NULL is treated as `""`
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   handle, key, or buf is NULL, or size is 0
 *       - ESP_ERR_INVALID_SIZE  Key is absent and fallback does not fit in size
 *       - Others                Error from nvs_get_str()
 */
esp_err_t settings_store_get_string(settings_store_handle_t handle, const char *key, char *buf, size_t size, const char *fallback);

/**
 * @brief Check whether a key exists in the store's NVS namespace
 *
 * @param[in]  handle  Settings store handle
 * @param[in]  key     NVS key name
 * @param[out] exists  Set to true if the key exists (regardless of NVS value type), false otherwise
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, key, or exists is NULL
 *       - Others               Error from nvs_get_str()
 */
esp_err_t settings_store_has_key(settings_store_handle_t handle, const char *key, bool *exists);

/**
 * @brief Write and commit a string key in NVS
 *
 * @param[in] handle  Settings store handle
 * @param[in] key     NVS key name
 * @param[in] value   NUL-terminated string value
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, key, or value is NULL
 *       - Others               Error from nvs_set_str() or nvs_commit()
 */
esp_err_t settings_store_set_string(settings_store_handle_t handle, const char *key, const char *value);

/**
 * @brief Read a NUL-free record blob from NVS into a newly allocated string
 *
 * @note On success, caller owns *out and must release it with free().
 *
 * @param[in]  handle  Settings store handle
 * @param[in]  key     NVS record key
 * @param[out] out     Allocated NUL-terminated record string, set to NULL on failure
 *
 * @return
 *       - ESP_OK                    On success
 *       - ESP_ERR_INVALID_ARG       handle, key, or out is NULL
 *       - ESP_ERR_NOT_FOUND         Record key does not exist
 *       - ESP_ERR_INVALID_SIZE      Stored blob is empty or exceeds 4096 bytes
 *       - ESP_ERR_NO_MEM            Out of memory
 *       - ESP_ERR_INVALID_RESPONSE  Stored blob contains an embedded NUL byte
 *       - Others                    Error from nvs_get_blob()
 */
esp_err_t settings_store_read_record(settings_store_handle_t handle, const char *key, char **out);

/**
 * @brief Write and commit a record string as a single NVS blob
 *
 * @param[in] handle  Settings store handle
 * @param[in] key     NVS record key
 * @param[in] record  Non-empty NUL-terminated record string of at most 4096 bytes
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   handle, key, or record is NULL
 *       - ESP_ERR_INVALID_SIZE  record is empty or exceeds 4096 bytes
 *       - Others                Error from nvs_set_blob() or nvs_commit()
 */
esp_err_t settings_store_write_record(settings_store_handle_t handle, const char *key, const char *record);

/**
 * @brief Erase a record key from NVS and commit
 *
 *        Missing keys are treated as success.
 *
 * @param[in] handle  Settings store handle
 * @param[in] key     NVS record key to erase
 *
 * @return
 *       - ESP_OK               On success, or key does not exist
 *       - ESP_ERR_INVALID_ARG  handle or key is NULL
 *       - Others               Error from nvs_erase_key() or nvs_commit()
 */
esp_err_t settings_store_erase_record(settings_store_handle_t handle, const char *key);

#ifdef __cplusplus
}
#endif
