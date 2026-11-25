/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded native JSON trees: depth 16, token separators/containers 4096; valid UTF-8, no embedded NUL.
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include "cJSON.h"
cJSON *claw_json_parse_bounded(const char *text, size_t length, size_t max_bytes);

// UTF-8 validity for length-delimited native text; empty input is valid.
bool claw_json_utf8_valid(const char *text, size_t length);

// Validate native JSON trees before serialization: depth <=16, unique object
// keys, finite numbers and valid UTF-8 strings/keys.
bool claw_json_tree_valid(const cJSON *value);
