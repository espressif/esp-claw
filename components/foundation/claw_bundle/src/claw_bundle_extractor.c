/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "psa/crypto.h"
#include "claw_utils_file.h"
#include "claw_bundle_private.h"

#define SHA256_BYTES 32
#define CRC_HEX_LEN 8

typedef enum {
    EXTRACT_PREFIX = 0,
    EXTRACT_TABLE,
    EXTRACT_DATA,
    EXTRACT_DONE,
    EXTRACT_FINISHED,
} extract_state_t;

struct claw_bundle_extractor_t {
    char *directory;
    claw_bundle_limits_t limits;
    claw_bundle_path_filter_t path_filter;
    void *filter_ctx;
    size_t expected_size;
    bool has_sha256;
    uint8_t expected_sha256[SHA256_BYTES];
    psa_hash_operation_t hash;
    extract_state_t state;
    esp_err_t error;
    uint8_t prefix[CLAW_BUNDLE_PREFIX_BYTES];
    char *table;
    size_t table_size, filled;
    bundle_entry_t *entries;
    size_t count, index, written;
    uint32_t crc;
    FILE *file;
    size_t received;
};

static esp_err_t fail(claw_bundle_extractor_handle_t h, esp_err_t err)
{
    if (h->error == ESP_OK) {
        h->error = err;
    }
    return h->error;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool parse_hex(const char *text, size_t length, uint8_t *out)
{
    if (!text || strlen(text) != length * 2) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        int high = hex_value(text[i * 2]), low = hex_value(text[i * 2 + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        out[i] = (uint8_t)(high << 4 | low);
    }
    return true;
}

static bool parse_crc(const char *text, uint32_t *out)
{
    uint8_t bytes[CRC_HEX_LEN / 2];
    if (!parse_hex(text, sizeof(bytes), bytes)) {
        return false;
    }
    *out = (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
    return true;
}

static bool parse_size(const cJSON *item, size_t maximum, size_t *out)
{
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    double value = cJSON_GetNumberValue(item);
    if (value < 0 || value != floor(value) || value > (double)maximum) {
        return false;
    }
    *out = (size_t)value;
    return true;
}

static esp_err_t check_path(claw_bundle_extractor_handle_t h, const char *path)
{
    for (const char *p = path; *p; ++p) {
        if ((unsigned char) * p > 0x7e) {
            return ESP_ERR_NOT_SUPPORTED; // Valid UTF-8 for the format, but this device stores ASCII names only.
        }
    }
    if (!bundle_path_valid(path)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return h->path_filter && !h->path_filter(path, h->filter_ctx) ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

static esp_err_t parse_entry(claw_bundle_extractor_handle_t h, const cJSON *item, size_t offset, bundle_entry_t *entry)
{
    const cJSON *path = cJSON_GetObjectItemCaseSensitive(item, "path");
    size_t entry_offset = 0;
    if (!cJSON_IsObject(item) || !cJSON_IsString(path) ||
            !parse_size(cJSON_GetObjectItemCaseSensitive(item, "offset"), SIZE_MAX, &entry_offset) || entry_offset != offset ||
            !parse_size(cJSON_GetObjectItemCaseSensitive(item, "size"), SIZE_MAX, &entry->size) ||
            !parse_crc(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "crc32")), &entry->crc32)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (entry->size > h->limits.max_file_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = check_path(h, path->valuestring);
    if (err != ESP_OK) {
        return err;
    }
    entry->path = strdup(path->valuestring);
    return entry->path ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t parse_table(claw_bundle_extractor_handle_t h)
{
    cJSON *root = cJSON_ParseWithLength(h->table, h->table_size);
    free(h->table);
    h->table = NULL;
    if (!root) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(root, "files");
    int count = cJSON_GetArraySize(files);
    esp_err_t err = cJSON_IsArray(files) && count > 0 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK && (size_t)count > h->limits.max_files) {
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        h->entries = calloc((size_t)count, sizeof(*h->entries));
        err = h->entries ? ESP_OK : ESP_ERR_NO_MEM;
    }
    size_t total = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, files) {
        if (err != ESP_OK) {
            break;
        }
        err = parse_entry(h, item, total, &h->entries[h->count]);
        if (err == ESP_OK) {
            total += h->entries[h->count++].size;
            err = total > h->limits.max_total_bytes ? ESP_ERR_INVALID_SIZE : ESP_OK;
        }
    }
    cJSON_Delete(root);
    if (err == ESP_OK) {
        err = bundle_check_conflicts(h->entries, h->count);
    }
    size_t bundle_size = CLAW_BUNDLE_PREFIX_BYTES + h->table_size + total;
    if (err == ESP_OK && h->expected_size && bundle_size != h->expected_size) {
        err = ESP_ERR_INVALID_SIZE;
    }
    return err;
}

static esp_err_t open_file(claw_bundle_extractor_handle_t h, const bundle_entry_t *entry)
{
    char *path = NULL;
    if (asprintf(&path, "%s/%s", h->directory, entry->path) < 0) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = claw_utils_file_make_parent_dirs(path);
    if (err == ESP_OK) {
        // Exclusive creation never follows or truncates an existing entry.
        h->file = claw_utils_file_create_exclusive(path);
        err = h->file ? ESP_OK : ESP_FAIL;
    }
    free(path);
    h->written = 0;
    h->crc = 0;
    return err;
}

static esp_err_t close_file(claw_bundle_extractor_handle_t h)
{
    FILE *file = h->file;
    h->file = NULL;
    bool ok = !fflush(file) && !fsync(fileno(file));
    if (fclose(file)) {
        ok = false;
    }
    if (!ok) {
        return ESP_FAIL;
    }
    return h->crc == h->entries[h->index].crc32 ? ESP_OK : ESP_ERR_INVALID_CRC;
}

/* Opens the next non-empty file; empty files are created and verified immediately. */
static esp_err_t advance(claw_bundle_extractor_handle_t h)
{
    while (h->index < h->count) {
        esp_err_t err = open_file(h, &h->entries[h->index]);
        if (err != ESP_OK || h->entries[h->index].size) {
            return err;
        }
        err = close_file(h);
        if (err != ESP_OK) {
            return err;
        }
        ++h->index;
    }
    h->state = EXTRACT_DONE;
    return ESP_OK;
}

static size_t consume_prefix(claw_bundle_extractor_handle_t h, const uint8_t *data, size_t length)
{
    size_t used = sizeof(h->prefix) - h->filled;
    used = used < length ? used : length;
    memcpy(h->prefix + h->filled, data, used);
    h->filled += used;
    if (h->filled < sizeof(h->prefix)) {
        return used;
    }
    const uint8_t *p = h->prefix;
    if (memcmp(p, g_bundle_magic, BUNDLE_MAGIC_BYTES)) {
        fail(h, ESP_ERR_INVALID_RESPONSE);
        return used;
    }
    uint16_t version = (uint16_t)(p[BUNDLE_VERSION_OFFSET] | p[BUNDLE_VERSION_OFFSET + 1] << 8);
    uint16_t flags = (uint16_t)(p[BUNDLE_FLAGS_OFFSET] | p[BUNDLE_FLAGS_OFFSET + 1] << 8);
    const uint8_t *size = p + BUNDLE_TABLE_LENGTH_OFFSET;
    h->table_size = (size_t)size[0] | (size_t)size[1] << 8 | (size_t)size[2] << 16 | (size_t)size[3] << 24;
    if (version != BUNDLE_VERSION || flags) {
        fail(h, ESP_ERR_NOT_SUPPORTED);
    } else if (!h->table_size) {
        fail(h, ESP_ERR_INVALID_RESPONSE);
    } else if (h->table_size > h->limits.max_table_bytes) {
        fail(h, ESP_ERR_INVALID_SIZE);
    } else if (!(h->table = malloc(h->table_size))) {
        fail(h, ESP_ERR_NO_MEM);
    } else {
        h->state = EXTRACT_TABLE;
        h->filled = 0;
    }
    return used;
}

static size_t consume_table(claw_bundle_extractor_handle_t h, const uint8_t *data, size_t length)
{
    size_t used = h->table_size - h->filled;
    used = used < length ? used : length;
    memcpy(h->table + h->filled, data, used);
    h->filled += used;
    if (h->filled == h->table_size) {
        esp_err_t err = parse_table(h);
        if (err == ESP_OK) {
            h->state = EXTRACT_DATA;
            err = advance(h);
        }
        fail(h, err);
    }
    return used;
}

static size_t consume_data(claw_bundle_extractor_handle_t h, const uint8_t *data, size_t length)
{
    const bundle_entry_t *entry = &h->entries[h->index];
    size_t used = entry->size - h->written;
    used = used < length ? used : length;
    if (fwrite(data, 1, used, h->file) != used) {
        fail(h, ESP_FAIL);
        return used;
    }
    h->crc = bundle_crc_update(h->crc, data, used);
    h->written += used;
    if (h->written == entry->size) {
        esp_err_t err = close_file(h);
        if (err == ESP_OK) {
            ++h->index;
            err = advance(h);
        }
        fail(h, err);
    }
    return used;
}

esp_err_t claw_bundle_extractor_create(const claw_bundle_extractor_config_t *config,
                                       claw_bundle_extractor_handle_t *ret_handle)
{
    if (!config || !config->directory || !*config->directory || !ret_handle || !bundle_limits_valid(&config->limits)) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    claw_bundle_extractor_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->limits = config->limits;
    h->path_filter = config->path_filter;
    h->filter_ctx = config->filter_ctx;
    h->expected_size = config->expected_size;
    h->hash = psa_hash_operation_init();
    esp_err_t err = ESP_OK;
    if (config->expected_sha256) {
        h->has_sha256 = parse_hex(config->expected_sha256, SHA256_BYTES, h->expected_sha256);
        err = h->has_sha256 ? ESP_OK : ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_OK) {
        h->directory = strdup(config->directory);
        err = h->directory ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&h->hash, PSA_ALG_SHA_256) != PSA_SUCCESS)) {
        err = ESP_FAIL;
    }
    if (err != ESP_OK) {
        claw_bundle_extractor_delete(h);
        return err;
    }
    *ret_handle = h;
    return ESP_OK;
}

esp_err_t claw_bundle_extractor_write(claw_bundle_extractor_handle_t h, const void *data, size_t length)
{
    if (!h || (!data && length)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->error != ESP_OK) {
        return h->error;
    }
    if (h->state == EXTRACT_FINISHED) {
        return ESP_ERR_INVALID_STATE;
    }
    if (h->expected_size && length > h->expected_size - h->received) {
        return fail(h, ESP_ERR_INVALID_SIZE);
    }
    if (length && psa_hash_update(&h->hash, data, length) != PSA_SUCCESS) {
        return fail(h, ESP_FAIL);
    }
    h->received += length;
    const uint8_t *bytes = data;
    while (length && h->error == ESP_OK) {
        size_t used = 0;
        if (h->state == EXTRACT_PREFIX) {
            used = consume_prefix(h, bytes, length);
        } else if (h->state == EXTRACT_TABLE) {
            used = consume_table(h, bytes, length);
        } else if (h->state == EXTRACT_DATA) {
            used = consume_data(h, bytes, length);
        } else {
            fail(h, ESP_ERR_INVALID_RESPONSE); // Trailing bytes after the last file.
        }
        bytes += used;
        length -= used;
    }
    return h->error;
}

esp_err_t claw_bundle_extractor_finish(claw_bundle_extractor_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->error != ESP_OK) {
        return h->error;
    }
    if (h->state == EXTRACT_FINISHED) {
        return ESP_ERR_INVALID_STATE;
    }
    if (h->state != EXTRACT_DONE) {
        return fail(h, ESP_ERR_INVALID_SIZE);
    }
    uint8_t digest[SHA256_BYTES];
    size_t digest_length = 0;
    if (psa_hash_finish(&h->hash, digest, sizeof(digest), &digest_length) != PSA_SUCCESS || digest_length != sizeof(digest)) {
        return fail(h, ESP_FAIL);
    }
    if (h->has_sha256 && memcmp(digest, h->expected_sha256, sizeof(digest))) {
        return fail(h, ESP_ERR_INVALID_CRC);
    }
    h->state = EXTRACT_FINISHED;
    return ESP_OK;
}

size_t claw_bundle_extractor_received(claw_bundle_extractor_handle_t h)
{
    return h ? h->received : 0;
}

void claw_bundle_extractor_delete(claw_bundle_extractor_handle_t h)
{
    if (!h) {
        return;
    }
    if (h->file) {
        fclose(h->file);
        h->file = NULL;
    }
    psa_hash_abort(&h->hash);
    bundle_free_entries(h->entries, h->count);
    free(h->table);
    free(h->directory);
    free(h);
}
