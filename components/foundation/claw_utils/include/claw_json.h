/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdbool.h>
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Parse JSON text with bounded size, nesting depth, and token count
 *
 *        Rejects inputs exceeding max_bytes, invalid UTF-8, embedded NUL or `\u0000` escapes,
 *        nesting depth greater than 16, more than 4096 container/separator tokens, and trailing
 *        non-whitespace characters.
 *
 * @note Caller owns the returned cJSON tree and must free it with cJSON_Delete().
 *
 * @param[in] text       JSON input buffer
 * @param[in] length     Byte length of text
 * @param[in] max_bytes  Maximum accepted input length in bytes
 *
 * @return Parsed cJSON root node, or NULL on validation or parse failure
 */
cJSON *claw_json_parse_bounded(const char *text, size_t length, size_t max_bytes);

/**
 * @brief Validate UTF-8 encoding of a length-delimited byte buffer
 *
 *        Empty input (length == 0) is considered valid even when text is NULL.
 *
 * @param[in] text    Byte buffer to validate
 * @param[in] length  Number of bytes to inspect
 *
 * @return
 *       - true   Buffer contains valid UTF-8
 *       - false  text is NULL with non-zero length, or invalid UTF-8 was encountered
 */
bool claw_json_utf8_valid(const char *text, size_t length);

/**
 * @brief Validate a cJSON tree before serialization
 *
 *        Verifies nesting depth <= 16, unique object keys, finite numbers, and valid UTF-8
 *        in all object keys and string values.
 *
 * @param[in] value  Root cJSON node to validate
 *
 * @return
 *       - true   Tree satisfies all structural and encoding checks
 *       - false  value is NULL or fails any validation check
 */
bool claw_json_tree_valid(const cJSON *value);

#ifdef __cplusplus
}
#endif
