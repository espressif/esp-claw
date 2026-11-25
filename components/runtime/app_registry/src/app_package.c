/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_package.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifdef ESP_PLATFORM
#define package_stat stat // Firmware filesystems do not implement symbolic links.
#else
#define package_stat lstat
#endif
#define PACKAGE_CRC_POLYNOMIAL 0xedb88320U
struct app_package_t {
    char *directory;
    char *files[APP_PACKAGE_MAX_FILES];
    size_t count, bytes, directories;
    bool include_staging;
};
bool app_package_path_valid(const char *path)
{
    if (!path || !*path || strlen(path) >= APP_PACKAGE_MAX_PATH || strstr(path, "..")) {
        return false;
    }
    unsigned depth = 0;
    for (const char *part = path; *part;) {
        size_t length = strcspn(part, "/");
        if (!length || part[0] == '.' || part[length - 1] == '.' || ++depth > APP_PACKAGE_MAX_DEPTH) {
            return false;
        }
        for (size_t i = 0; i < length; ++i) {
            unsigned char c = part[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-' || c == '.')) {
                return false;
            }
        }
        part += length;
        if (*part && !*++part) {
            return false;
        }
    }
    return true;
}

static esp_err_t collect(app_package_handle_t h, const char *relative, unsigned depth)
{
    if (depth > APP_PACKAGE_MAX_DEPTH || ++h->directories > APP_PACKAGE_MAX_FILES * APP_PACKAGE_MAX_DEPTH) {
        return ESP_ERR_INVALID_SIZE;
    }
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
        if (asprintf(&name, "%s%s%s", relative, *relative ? "/" : "", item->d_name) < 0 ||
                asprintf(&path, "%s/%s", h->directory, name) < 0) {
            err = ESP_ERR_NO_MEM;
        }
        struct stat st;
        if (err == ESP_OK && (!app_package_path_valid(name) || package_stat(path, &st))) {
            err = ESP_ERR_INVALID_ARG;
        }
        if (err == ESP_OK && !h->include_staging) {
            size_t length = strlen(name);
            if ((length >= 5 && !strcmp(name + length - 5, ".part")) ||
                    (length >= 4 && !strcmp(name + length - 4, ".old"))) {
                err = ESP_ERR_INVALID_STATE;
            }
        }
        if (err == ESP_OK && S_ISDIR(st.st_mode)) {
            err = collect(h, name, depth + 1);
        } else if (err == ESP_OK) {
            if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > APP_PACKAGE_MAX_FILE_BYTES ||
                    h->count == APP_PACKAGE_MAX_FILES || h->bytes + (size_t)st.st_size > APP_PACKAGE_MAX_BYTES) {
                err = ESP_ERR_INVALID_SIZE;
            }
            for (size_t i = 0; err == ESP_OK && i < h->count; ++i) {
                if (!strcasecmp(h->files[i], name)) {
                    err = ESP_ERR_INVALID_ARG;
                }
            }
            if (err == ESP_OK) {
                h->files[h->count++] = name;
                name = NULL;
                h->bytes += st.st_size;
            }
        }
        free(name); free(path);
    }
    closedir(dir);
    return err;
}

static int compare(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

esp_err_t app_package_create(const app_package_config_t *config, app_package_handle_t *out)
{
    if (!config || !config->directory || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    app_package_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->directory = strdup(config->directory);
    h->include_staging = config->include_staging;
    esp_err_t err = h->directory ? collect(h, "", 0) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        qsort(h->files, h->count, sizeof(*h->files), compare);
        *out = h;
    } else {
        app_package_delete(h);
    }
    return err;
}

void app_package_delete(app_package_handle_t h)
{
    if (!h) {
        return;
    }
    for (size_t i = 0; i < h->count; ++i) {
        free(h->files[i]);
    }
    free(h->directory); free(h);
}

size_t app_package_file_count(app_package_handle_t h)
{
    return h ? h->count : 0;
}

size_t app_package_bytes(app_package_handle_t h)
{
    return h ? h->bytes : 0;
}

const char *app_package_file(app_package_handle_t h, size_t i)
{
    return h && i < h->count ? h->files[i] : NULL;
}

static uint32_t crc_update(uint32_t crc, const unsigned char *data, size_t bytes)
{
    while (bytes--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) ? PACKAGE_CRC_POLYNOMIAL : 0);
        }
    }
    return crc;
}

esp_err_t app_package_revision(app_package_handle_t h, char out[APP_PACKAGE_REVISION_SIZE])
{
    if (!h || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < h->count; ++i) {
        char *path = NULL;
        if (asprintf(&path, "%s/%s", h->directory, h->files[i]) < 0) {
            return ESP_ERR_NO_MEM;
        }
        FILE *file = fopen(path, "rb"); free(path);
        if (!file) {
            return ESP_FAIL;
        }
        crc = crc_update(crc, (const unsigned char *)h->files[i], strlen(h->files[i]) + 1);
        unsigned char buffer[128];
        size_t read, total = 0;
        while ((read = fread(buffer, 1, sizeof(buffer), file))) {
            total += read;
            if (total > APP_PACKAGE_MAX_FILE_BYTES) {
                fclose(file);
                return ESP_ERR_INVALID_SIZE;
            }
            crc = crc_update(crc, buffer, read);
        }
        bool ok = !ferror(file);
        if (fclose(file)) {
            ok = false;
        }
        if (!ok) {
            return ESP_FAIL;
        }
        // Length separates content from the next pathname, including embedded NULs.
        unsigned char length[4] = {total, total >> 8, total >> 16, total >> 24};
        crc = crc_update(crc, length, sizeof(length));
    }
    snprintf(out, APP_PACKAGE_REVISION_SIZE, "%08lx", (unsigned long)(crc ^ UINT32_MAX));
    return ESP_OK;
}
