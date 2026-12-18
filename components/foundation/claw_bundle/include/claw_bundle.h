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
 * @brief Byte length of the fixed bundle prefix (magic, version, flags and table length)
 */
#define CLAW_BUNDLE_PREFIX_BYTES 16

/**
 * @brief Maximum byte length of a bundle file path, excluding NUL
 */
#define CLAW_BUNDLE_MAX_PATH_BYTES 240

/**
 * @brief Byte length of a lowercase hex SHA-256 digest, excluding NUL
 */
#define CLAW_BUNDLE_SHA256_HEX_LEN 64

/**
 * @brief Size limits applied to a bundle before any file content is written or read
 */
typedef struct {
    size_t max_files;        /*!< Maximum number of file entries; must be non-zero */
    size_t max_file_bytes;   /*!< Maximum size of a single file */
    size_t max_total_bytes;  /*!< Maximum sum of all file sizes */
    size_t max_table_bytes;  /*!< Maximum byte length of the JSON file table; must be non-zero */
} claw_bundle_limits_t;

/**
 * @brief Optional device-specific path check applied after the format path rules
 *
 * @param[in] path      NUL-terminated bundle-relative path that already passed the format rules
 * @param[in] user_ctx  Caller context from the configuration
 *
 * @return true to accept the path, false to reject the bundle with ESP_ERR_NOT_SUPPORTED
 */
typedef bool (*claw_bundle_path_filter_t)(const char *path, void *user_ctx);

/**
 * @brief Streaming ESPCLAW v1 bundle extractor
 *
 *        Bytes are pushed in arbitrary chunks. The whole file table is validated before the first
 *        file is created; each file CRC is checked when it completes and the whole-bundle SHA-256
 *        when the extraction finishes. Failures are sticky.
 */
typedef struct claw_bundle_extractor_t *claw_bundle_extractor_handle_t;

/**
 * @brief Extractor configuration
 */
typedef struct {
    const char *directory;                  /*!< Target directory for extracted files; owned by the caller and expected to be empty */
    claw_bundle_limits_t limits;            /*!< Size limits checked against the file table */
    claw_bundle_path_filter_t path_filter;  /*!< Optional stricter path check, or NULL */
    void *filter_ctx;                       /*!< Context passed to path_filter */
    size_t expected_size;                   /*!< Exact bundle byte size, or 0 when unknown */
    const char *expected_sha256;            /*!< Lowercase hex SHA-256 of the whole bundle, or NULL to skip */
} claw_bundle_extractor_config_t;

/**
 * @brief Create a bundle extractor
 *
 * @param[in]  config      Extractor configuration
 * @param[out] ret_handle  Created extractor handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, directory, limits, expected_sha256 or ret_handle is invalid
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - ESP_FAIL             Hash engine initialization failed
 */
esp_err_t claw_bundle_extractor_create(const claw_bundle_extractor_config_t *config,
                                       claw_bundle_extractor_handle_t *ret_handle);

/**
 * @brief Feed the next chunk of bundle bytes
 *
 * @param[in] handle  Extractor handle
 * @param[in] data    Chunk data; may be NULL when length is 0
 * @param[in] length  Chunk length in bytes
 *
 * @return
 *       - ESP_OK                    Chunk accepted
 *       - ESP_ERR_INVALID_ARG       handle is NULL or data is NULL with a non-zero length
 *       - ESP_ERR_INVALID_STATE     Extraction already finished
 *       - ESP_ERR_INVALID_RESPONSE  Malformed prefix, table, unsafe path or trailing data
 *       - ESP_ERR_NOT_SUPPORTED     Unknown format version, flags, or a path rejected by device rules
 *       - ESP_ERR_INVALID_SIZE      A limit or expected_size was exceeded
 *       - ESP_ERR_INVALID_CRC       A file CRC does not match its table entry
 *       - ESP_ERR_NO_MEM            Out of memory
 *       - ESP_FAIL                  Filesystem or hash failure
 */
esp_err_t claw_bundle_extractor_write(claw_bundle_extractor_handle_t handle, const void *data, size_t length);

/**
 * @brief Complete the extraction and verify the whole-bundle SHA-256
 *
 * @param[in] handle  Extractor handle
 *
 * @return
 *       - ESP_OK                 Every file was written and verified
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Extraction already finished
 *       - ESP_ERR_INVALID_SIZE   The bundle is truncated
 *       - ESP_ERR_INVALID_CRC    SHA-256 does not match expected_sha256
 *       - ESP_FAIL               Hash failure
 *       - Others                 Sticky error from an earlier claw_bundle_extractor_write()
 */
esp_err_t claw_bundle_extractor_finish(claw_bundle_extractor_handle_t handle);

/**
 * @brief Get the number of bundle bytes accepted so far, e.g. as an HTTP Range resume offset
 *
 * @param[in] handle  Extractor handle; NULL returns 0
 *
 * @return Accepted byte count
 */
size_t claw_bundle_extractor_received(claw_bundle_extractor_handle_t handle);

/**
 * @brief Delete an extractor and close any open file
 *
 *        Files already written stay in the target directory; the caller owns its cleanup.
 *
 * @param[in] handle  Extractor handle; NULL is ignored
 */
void claw_bundle_extractor_delete(claw_bundle_extractor_handle_t handle);

/**
 * @brief Streaming ESPCLAW v1 bundle packer for a local package directory
 *
 *        Creation walks the directory, computes every file CRC and builds the file table, so the
 *        exact bundle size is known before the first byte is read. The output is byte-identical to
 *        the Skills Lab reference packer.
 */
typedef struct claw_bundle_packer_t *claw_bundle_packer_handle_t;

/**
 * @brief Packer configuration
 */
typedef struct {
    const char *directory;                  /*!< Package directory to pack */
    claw_bundle_limits_t limits;            /*!< Size limits checked while walking the directory */
    claw_bundle_path_filter_t path_filter;  /*!< Optional stricter path check, or NULL */
    void *filter_ctx;                       /*!< Context passed to path_filter */
} claw_bundle_packer_config_t;

/**
 * @brief Create a packer and scan the package directory
 *
 * @param[in]  config      Packer configuration
 * @param[out] ret_handle  Created packer handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid config or ret_handle, or a path or file type is not packable
 *       - ESP_ERR_NOT_SUPPORTED  A path was rejected by path_filter
 *       - ESP_ERR_NOT_FOUND      Directory is missing or contains no files
 *       - ESP_ERR_INVALID_SIZE   A limit was exceeded
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_FAIL               Filesystem read failure
 */
esp_err_t claw_bundle_packer_create(const claw_bundle_packer_config_t *config, claw_bundle_packer_handle_t *ret_handle);

/**
 * @brief Get the exact bundle size in bytes
 *
 * @param[in] handle  Packer handle; NULL returns 0
 *
 * @return Bundle size
 */
size_t claw_bundle_packer_size(claw_bundle_packer_handle_t handle);

/**
 * @brief Read the next bundle bytes
 *
 * @param[in]  handle    Packer handle
 * @param[out] buffer    Destination buffer
 * @param[in]  capacity  Buffer capacity in bytes
 * @param[out] length    Bytes written to buffer; 0 once the whole bundle has been read
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, buffer or length is NULL
 *       - ESP_ERR_INVALID_STATE  A file changed after the packer was created
 *       - ESP_FAIL               Filesystem read failure
 */
esp_err_t claw_bundle_packer_read(claw_bundle_packer_handle_t handle, void *buffer, size_t capacity, size_t *length);

/**
 * @brief Delete a packer and close any open file
 *
 * @param[in] handle  Packer handle; NULL is ignored
 */
void claw_bundle_packer_delete(claw_bundle_packer_handle_t handle);

#ifdef __cplusplus
}
#endif
