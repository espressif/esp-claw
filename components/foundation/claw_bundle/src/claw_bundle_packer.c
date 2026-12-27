/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "claw_bundle_private.h"

#ifdef ESP_PLATFORM
#define packer_stat stat // Firmware filesystems do not implement symbolic links.
#else
#define packer_stat lstat
#endif

#define PACKER_IO_BUFFER_BYTES 1024

struct claw_bundle_packer_t {
    char *directory;
    claw_bundle_limits_t limits;
    claw_bundle_path_filter_t path_filter;
    void *filter_ctx;
    bundle_entry_t *entries;
    size_t count, capacity, file_bytes;
    uint8_t prefix[CLAW_BUNDLE_PREFIX_BYTES];
    char *table;
    size_t table_size, total, position;
    size_t index, done;
    uint32_t crc;
    FILE *file;
    esp_err_t error;
};

static esp_err_t add_file(claw_bundle_packer_handle_t h, const char *relative, size_t size)
{
    if (h->count == h->limits.max_files || size > h->limits.max_file_bytes ||
            size > h->limits.max_total_bytes - h->file_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (h->count == h->capacity) {
        size_t capacity = h->capacity ? h->capacity * 2 : 16;
        bundle_entry_t *entries = realloc(h->entries, capacity * sizeof(*entries));
        if (!entries) {
            return ESP_ERR_NO_MEM;
        }
        h->entries = entries;
        h->capacity = capacity;
    }
    char *path = strdup(relative);
    if (!path) {
        return ESP_ERR_NO_MEM;
    }
    h->entries[h->count++] = (bundle_entry_t) {
        .path = path, .size = size
    };
    h->file_bytes += size;
    return ESP_OK;
}

static esp_err_t walk(claw_bundle_packer_handle_t h, const char *relative)
{
    char *directory = NULL;
    if (asprintf(&directory, "%s%s%s", h->directory, *relative ? "/" : "", relative) < 0) {
        return ESP_ERR_NO_MEM;
    }
    DIR *dir = opendir(directory);
    free(directory);
    if (!dir) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = ESP_OK;
    struct dirent *item;
    while (err == ESP_OK && (item = readdir(dir))) {
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, "..")) {
            continue;
        }
        char *name = NULL, *path = NULL;
        if (asprintf(&name, "%s%s%s", relative, *relative ? "/" : "", item->d_name) < 0) {
            name = NULL;
            err = ESP_ERR_NO_MEM;
        } else if (asprintf(&path, "%s/%s", h->directory, name) < 0) {
            path = NULL;
            err = ESP_ERR_NO_MEM;
        }
        struct stat st;
        if (err == ESP_OK && (!bundle_path_valid(name) || packer_stat(path, &st))) {
            err = ESP_ERR_INVALID_ARG;
        }
        if (err == ESP_OK && h->path_filter && !h->path_filter(name, h->filter_ctx)) {
            err = ESP_ERR_NOT_SUPPORTED;
        }
        if (err == ESP_OK && S_ISDIR(st.st_mode)) {
            err = walk(h, name);
        } else if (err == ESP_OK) {
            err = S_ISREG(st.st_mode) && st.st_size >= 0 ? add_file(h, name, (size_t)st.st_size) : ESP_ERR_INVALID_ARG;
        }
        free(name);
        free(path);
    }
    closedir(dir);
    return err;
}

static int compare_entries(const void *a, const void *b)
{
    // Byte order matches the reference packer's UTF-8 sort.
    return strcmp(((const bundle_entry_t *)a)->path, ((const bundle_entry_t *)b)->path);
}

static FILE *open_entry(claw_bundle_packer_handle_t h, const bundle_entry_t *entry)
{
    char *path = NULL;
    if (asprintf(&path, "%s/%s", h->directory, entry->path) < 0) {
        return NULL;
    }
    FILE *file = fopen(path, "rb");
    free(path);
    return file;
}

static esp_err_t compute_crc(claw_bundle_packer_handle_t h, bundle_entry_t *entry)
{
    FILE *file = open_entry(h, entry);
    if (!file) {
        return ESP_FAIL;
    }
    uint8_t buffer[PACKER_IO_BUFFER_BYTES];
    size_t total = 0, read;
    uint32_t crc = 0;
    while ((read = fread(buffer, 1, sizeof(buffer), file))) {
        total += read;
        crc = bundle_crc_update(crc, buffer, read);
    }
    bool ok = !ferror(file);
    fclose(file);
    if (!ok) {
        return ESP_FAIL;
    }
    entry->crc32 = crc;
    return total == entry->size ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static size_t escaped_length(const char *text)
{
    size_t length = 0;
    for (; *text; ++text) {
        length += *text == '"' ? 2 : 1;
    }
    return length;
}

static char *append_escaped(char *out, const char *text)
{
    for (; *text; ++text) {
        if (*text == '"') {
            *out++ = '\\';
        }
        *out++ = *text;
    }
    return out;
}

#define TABLE_HEAD "{\"files\":["
#define TABLE_TAIL "]}"
#define ENTRY_HEAD "{\"path\":\""
#define ENTRY_FORMAT "\",\"offset\":%zu,\"size\":%zu,\"crc32\":\"%08" PRIx32 "\"}"

/* Same key order and spacing as JSON.stringify in the reference packer. */
static esp_err_t build_table(claw_bundle_packer_handle_t h)
{
    size_t length = strlen(TABLE_HEAD) + strlen(TABLE_TAIL), offset = 0;
    for (size_t i = 0; i < h->count; ++i) {
        int tail = snprintf(NULL, 0, ENTRY_FORMAT, offset, h->entries[i].size, h->entries[i].crc32);
        if (tail < 0) {
            return ESP_FAIL;
        }
        length += (i ? 1 : 0) + strlen(ENTRY_HEAD) + escaped_length(h->entries[i].path) + (size_t)tail;
        offset += h->entries[i].size;
    }
    if (length > h->limits.max_table_bytes || length > UINT32_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    h->table = malloc(length + 1);
    if (!h->table) {
        return ESP_ERR_NO_MEM;
    }
    char *out = h->table;
    out += sprintf(out, "%s", TABLE_HEAD);
    offset = 0;
    for (size_t i = 0; i < h->count; ++i) {
        out += sprintf(out, "%s%s", i ? "," : "", ENTRY_HEAD);
        out = append_escaped(out, h->entries[i].path);
        out += sprintf(out, ENTRY_FORMAT, offset, h->entries[i].size, h->entries[i].crc32);
        offset += h->entries[i].size;
    }
    sprintf(out, "%s", TABLE_TAIL);
    h->table_size = length;
    return ESP_OK;
}

static void build_prefix(claw_bundle_packer_handle_t h)
{
    uint8_t *p = h->prefix;
    memcpy(p, g_bundle_magic, BUNDLE_MAGIC_BYTES);
    p[BUNDLE_VERSION_OFFSET] = BUNDLE_VERSION;
    uint32_t size = (uint32_t)h->table_size;
    for (size_t i = 0; i < sizeof(size); ++i) {
        p[BUNDLE_TABLE_LENGTH_OFFSET + i] = (uint8_t)(size >> (i * 8));
    }
}

esp_err_t claw_bundle_packer_create(const claw_bundle_packer_config_t *config, claw_bundle_packer_handle_t *ret_handle)
{
    if (!config || !config->directory || !*config->directory || !ret_handle || !bundle_limits_valid(&config->limits)) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_handle = NULL;
    claw_bundle_packer_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->limits = config->limits;
    h->path_filter = config->path_filter;
    h->filter_ctx = config->filter_ctx;
    h->directory = strdup(config->directory);
    esp_err_t err = h->directory ? walk(h, "") : ESP_ERR_NO_MEM;
    if (err == ESP_OK && !h->count) {
        err = ESP_ERR_NOT_FOUND;
    }
    if (err == ESP_OK) {
        qsort(h->entries, h->count, sizeof(*h->entries), compare_entries);
        err = bundle_check_conflicts(h->entries, h->count) == ESP_OK ? ESP_OK : ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; err == ESP_OK && i < h->count; ++i) {
        err = compute_crc(h, &h->entries[i]);
    }
    if (err == ESP_OK) {
        err = build_table(h);
    }
    if (err != ESP_OK) {
        claw_bundle_packer_delete(h);
        return err;
    }
    build_prefix(h);
    h->total = CLAW_BUNDLE_PREFIX_BYTES + h->table_size + h->file_bytes;
    *ret_handle = h;
    return ESP_OK;
}

size_t claw_bundle_packer_size(claw_bundle_packer_handle_t h)
{
    return h ? h->total : 0;
}

static esp_err_t read_file_data(claw_bundle_packer_handle_t h, uint8_t *out, size_t capacity, size_t *used)
{
    const bundle_entry_t *entry = &h->entries[h->index];
    if (!h->file) {
        h->file = open_entry(h, entry);
        h->done = 0;
        h->crc = 0;
        if (!h->file) {
            return ESP_FAIL;
        }
    }
    size_t want = entry->size - h->done;
    want = want < capacity ? want : capacity;
    *used = want ? fread(out, 1, want, h->file) : 0;
    if (*used < want) {
        return ferror(h->file) ? ESP_FAIL : ESP_ERR_INVALID_STATE;
    }
    h->crc = bundle_crc_update(h->crc, out, *used);
    h->done += *used;
    if (h->done == entry->size) {
        fclose(h->file);
        h->file = NULL;
        ++h->index;
        // The table already promised this CRC; changed content must not reach the server.
        return h->crc == entry->crc32 ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t claw_bundle_packer_read(claw_bundle_packer_handle_t h, void *buffer, size_t capacity, size_t *length)
{
    if (!h || !buffer || !length) {
        return ESP_ERR_INVALID_ARG;
    }
    *length = 0;
    uint8_t *out = buffer;
    while (h->error == ESP_OK && capacity && h->position < h->total) {
        size_t used = 0;
        size_t table_end = CLAW_BUNDLE_PREFIX_BYTES + h->table_size;
        if (h->position < table_end) {
            const uint8_t *source = h->position < CLAW_BUNDLE_PREFIX_BYTES ? h->prefix + h->position :
                                    (const uint8_t *)h->table + (h->position - CLAW_BUNDLE_PREFIX_BYTES);
            size_t end = h->position < CLAW_BUNDLE_PREFIX_BYTES ? CLAW_BUNDLE_PREFIX_BYTES : table_end;
            used = end - h->position < capacity ? end - h->position : capacity;
            memcpy(out, source, used);
        } else {
            h->error = read_file_data(h, out, capacity, &used);
        }
        h->position += used;
        out += used;
        capacity -= used;
        *length += used;
    }
    return h->error;
}

void claw_bundle_packer_delete(claw_bundle_packer_handle_t h)
{
    if (!h) {
        return;
    }
    if (h->file) {
        fclose(h->file);
        h->file = NULL;
    }
    bundle_free_entries(h->entries, h->count);
    free(h->table);
    free(h->directory);
    free(h);
}
