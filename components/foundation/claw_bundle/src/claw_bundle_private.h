/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include "claw_bundle.h"

#define BUNDLE_MAGIC_BYTES 8
#define BUNDLE_VERSION 1
#define BUNDLE_VERSION_OFFSET 8
#define BUNDLE_FLAGS_OFFSET 10
#define BUNDLE_TABLE_LENGTH_OFFSET 12

extern const uint8_t g_bundle_magic[BUNDLE_MAGIC_BYTES];

typedef struct {
    char *path;
    size_t size;
    uint32_t crc32;
} bundle_entry_t;

/* Format rules: printable ASCII without '\\' or ':', non-empty segments not ending in '.' or ' '. */
bool bundle_path_valid(const char *path);

esp_err_t bundle_check_conflicts(const bundle_entry_t *entries, size_t count);

bool bundle_limits_valid(const claw_bundle_limits_t *limits);

uint32_t bundle_crc_update(uint32_t crc, const void *data, size_t length);

void bundle_free_entries(bundle_entry_t *entries, size_t count);
