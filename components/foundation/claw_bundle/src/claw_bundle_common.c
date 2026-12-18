/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_rom_crc.h"
#include "claw_bundle_private.h"

const uint8_t g_bundle_magic[BUNDLE_MAGIC_BYTES] = {'E', 'S', 'P', 'C', 'L', 'A', 'W', '\0'};

bool bundle_path_valid(const char *path)
{
    size_t length = path ? strlen(path) : 0;
    if (!length || length > CLAW_BUNDLE_MAX_PATH_BYTES) {
        return false;
    }
    size_t start = 0;
    for (size_t i = 0; i <= length; ++i) {
        unsigned char c = i < length ? (unsigned char)path[i] : '/';
        if (c == '/') {
            // Empty, ".", ".." and trailing dot/space segments are all rejected here.
            if (i == start || path[i - 1] == '.' || path[i - 1] == ' ') {
                return false;
            }
            start = i + 1;
        } else if (c < 0x20 || c > 0x7e || c == '\\' || c == ':') {
            return false;
        }
    }
    return true;
}

static bool is_parent(const char *parent, const char *child)
{
    size_t length = strlen(parent);
    return strlen(child) > length && !strncasecmp(parent, child, length) && child[length] == '/';
}

esp_err_t bundle_check_conflicts(const bundle_entry_t *entries, size_t count)
{
    // FAT names are case-insensitive, so case aliases are duplicates.
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = i + 1; j < count; ++j) {
            const char *a = entries[i].path, *b = entries[j].path;
            if (!strcasecmp(a, b) || is_parent(a, b) || is_parent(b, a)) {
                return ESP_ERR_INVALID_RESPONSE;
            }
        }
    }
    return ESP_OK;
}

bool bundle_limits_valid(const claw_bundle_limits_t *limits)
{
    return limits->max_files && limits->max_table_bytes;
}

uint32_t bundle_crc_update(uint32_t crc, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    while (length) {
        uint32_t chunk = length > UINT32_MAX ? UINT32_MAX : (uint32_t)length;
        crc = esp_rom_crc32_le(crc, bytes, chunk);
        bytes += chunk;
        length -= chunk;
    }
    return crc;
}

void bundle_free_entries(bundle_entry_t *entries, size_t count)
{
    if (!entries) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        free(entries[i].path);
    }
    free(entries);
}
