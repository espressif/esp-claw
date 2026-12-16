/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_log.h"

#define HTTP_SERVER_UPLOAD_BUFFER_SIZE (16 * 1024)
#define HTTP_SERVER_UPLOAD_RECV_RETRIES 2

static const char *TAG = "http_server_files_api";

static int ensure_directory(const char *path, mode_t mode)
{
    struct stat info;
    // FATFS mount roots exist, but mkdir(root) returns EINVAL, not EEXIST.
    if (stat(path, &info) == 0) {
        return S_ISDIR(info.st_mode) ? 0 : -1;
    }
    if (errno != ENOENT) {
        return -1;
    }
    if (mkdir(path, mode) == 0) {
        return 0;
    }
    return errno == EEXIST && stat(path, &info) == 0 && S_ISDIR(info.st_mode) ? 0 : -1;
}

static int mkdir_parents(char *path, mode_t mode)
{
    if (!path || path[0] != '/') {
        return -1;
    }
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (ensure_directory(path, mode) != 0) {
            *p = '/';
            return -1;
        }
        *p = '/';
    }
    return ensure_directory(path, mode);
}

#define HTTP_FILES_PAGE_DEFAULT 32
#define HTTP_FILES_PAGE_MAX 64
static esp_err_t file_list_number(httpd_req_t *req, const char *name, uint32_t fallback, uint32_t *out)
{
    char value[16];
    esp_err_t err = http_server_query_get(req, name, value, sizeof(value));
    if (err == ESP_ERR_NOT_FOUND) {
        *out = fallback;
        return ESP_OK;
    }
    if (err != ESP_OK || value[0] < '0' || value[0] > '9') {
        return ESP_ERR_INVALID_ARG;
    }
    char *end;
    errno = 0;
    unsigned long number = strtoul(value, &end, 10);
    if (*end || errno || number > UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (uint32_t)number;
    return ESP_OK;
}

static esp_err_t files_list_handler(httpd_req_t *req)
{
    uint32_t offset, limit;
    if (file_list_number(req, "offset", 0, &offset) != ESP_OK ||
            file_list_number(req, "limit", HTTP_FILES_PAGE_DEFAULT, &limit) != ESP_OK || !limit || limit > HTTP_FILES_PAGE_MAX) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid directory page");
    }
    char relative_path[HTTP_SERVER_PATH_MAX] = "/";
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        strlcpy(relative_path, "/", sizeof(relative_path));
    }

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    DIR *dir = opendir(full_path);
    if (!dir) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Directory not found");
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *entries = cJSON_CreateArray();
    if (!root || !entries) {
        closedir(dir);
        cJSON_Delete(root);
        cJSON_Delete(entries);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    if (!cJSON_AddStringToObject(root, "path", relative_path) || !cJSON_AddItemToObject(root, "entries", entries)) {
        cJSON_Delete(entries);
        goto no_memory;
    }

    uint32_t cursor = 0, emitted = 0;
    bool more = false;
    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (cursor < offset) {
            ++cursor;
            continue;
        }
        if (emitted == limit) {
            more = true;
            break;
        }
        ++cursor;
        char child_relative[HTTP_SERVER_PATH_MAX];
        char child_full[HTTP_SERVER_PATH_MAX];
        if (!http_server_build_child_relative_path(relative_path, entry->d_name, child_relative, sizeof(child_relative)) ||
                http_server_resolve_storage_path(child_relative, child_full, sizeof(child_full)) != ESP_OK) {
            continue;
        }

        struct stat st = {0};
        if (stat(child_full, &st) != 0) {
            continue;
        }

        cJSON *item = cJSON_CreateObject();
        if (!item) {
            goto no_memory;
        }
        if (!cJSON_AddStringToObject(item, "name", entry->d_name) ||
                !cJSON_AddStringToObject(item, "path", child_relative) ||
                !cJSON_AddBoolToObject(item, "is_dir", S_ISDIR(st.st_mode)) ||
                !cJSON_AddNumberToObject(item, "size", (double)st.st_size) || !cJSON_AddItemToArray(entries, item)) {
            cJSON_Delete(item);
            goto no_memory;
        }
        ++emitted;
    }

    if (!(more ? cJSON_AddNumberToObject(root, "next_offset", cursor) : cJSON_AddNullToObject(root, "next_offset"))) {
        goto no_memory;
    }
    closedir(dir);
    return http_server_send_json_response(req, root);
no_memory:
    closedir(dir);
    cJSON_Delete(root);
    httpd_resp_send_500(req);
    return ESP_ERR_NO_MEM;
}

static esp_err_t file_download_handler(httpd_req_t *req)
{
    char relative_path[HTTP_SERVER_PATH_MAX];
    // Browsers percent-encode non-ASCII names; check safety only after decoding.
    if (http_server_uri_path_copy(req->uri + strlen("/files"), relative_path, sizeof(relative_path)) != ESP_OK ||
            !http_server_path_is_safe(relative_path)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    struct stat st = {0};
    if (stat(full_path, &st) != 0 || S_ISDIR(st.st_mode)) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
    }

    FILE *file = fopen(full_path, "rb");
    if (!file) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open file");
    }

    char *scratch = http_server_alloc_scratch_buffer();
    if (!scratch) {
        fclose(file);
        httpd_resp_send_500(req);
        return ESP_ERR_NO_MEM;
    }

    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    while (!feof(file)) {
        size_t read_bytes = fread(scratch, 1, HTTP_SERVER_SCRATCH_SIZE, file);
        if (read_bytes == 0) {
            /* fread returned 0: either clean EOF or a hard read error, which
             * also leaves feof() false and would otherwise spin forever and pin
             * this worker plus its scratch buffer. On a genuine read error,
             * leave the chunked stream unterminated and return ESP_FAIL so the
             * server aborts the connection: the client then sees a broken
             * transfer instead of a cleanly finished but silently truncated
             * file. (Headers may already be on the wire; aborting is still the
             * most honest signal we can give.) Clean EOF just ends the loop. */
            if (ferror(file)) {
                free(scratch);
                fclose(file);
                return ESP_FAIL;
            }
            break;
        }
        if (httpd_resp_send_chunk(req, scratch, read_bytes) != ESP_OK) {
            free(scratch);
            fclose(file);
            return ESP_FAIL;
        }
    }

    free(scratch);
    fclose(file);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t upload_send_error(httpd_req_t *req,
                                   httpd_err_code_t code,
                                   const char *message,
                                   size_t remaining)
{
    esp_err_t err = httpd_resp_send_err(req, code, message);
    // Returning ESP_FAIL forces httpd to close the socket immediately instead of hanging in purge recv.
    return remaining > 0 ? ESP_FAIL : err;
}

static esp_err_t files_upload_handler(httpd_req_t *req)
{
    char relative_path[HTTP_SERVER_PATH_MAX] = {0};
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        return upload_send_error(req, HTTPD_400_BAD_REQUEST, "Missing path", req->content_len);
    }
    if (req->content_len > HTTP_SERVER_UPLOAD_MAX_SIZE) {
        return upload_send_error(req, HTTPD_400_BAD_REQUEST, "Invalid upload size", req->content_len);
    }

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return upload_send_error(req, HTTPD_400_BAD_REQUEST, "Invalid path", req->content_len);
    }

    char parent_path[HTTP_SERVER_PATH_MAX];
    strlcpy(parent_path, full_path, sizeof(parent_path));
    char *slash = strrchr(parent_path, '/');
    if (!slash || slash == parent_path) {
        return upload_send_error(req, HTTPD_400_BAD_REQUEST, "Invalid path", req->content_len);
    }
    *slash = '\0';

    struct stat st = {0};
    if (stat(parent_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return upload_send_error(req, HTTPD_400_BAD_REQUEST, "Parent directory not found", req->content_len);
    }

    size_t remaining = req->content_len;
    if (remaining == 0) {
        FILE *empty_file = fopen(full_path, "wb");
        if (!empty_file) {
            ESP_LOGE(TAG, "Failed to create %s: errno=%d", full_path, errno);
            return upload_send_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create file", 0);
        }
        if (fclose(empty_file) != 0) {
            ESP_LOGE(TAG, "Failed to close %s: errno=%d", full_path, errno);
            unlink(full_path);
            return upload_send_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload failed", 0);
        }
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
        return httpd_resp_sendstr(req, "{\"ok\":true}");
    }

    size_t buf_size = remaining < HTTP_SERVER_UPLOAD_BUFFER_SIZE ? remaining : HTTP_SERVER_UPLOAD_BUFFER_SIZE;
    char *scratch = heap_caps_malloc_prefer(buf_size,
                                            2,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!scratch && buf_size > HTTP_SERVER_SCRATCH_SIZE) {
        buf_size = HTTP_SERVER_SCRATCH_SIZE;
        scratch = http_server_alloc_scratch_buffer();
    }
    if (!scratch) {
        ESP_LOGE(TAG, "Failed to allocate upload buffer for %s", full_path);
        return upload_send_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory", remaining);
    }

    ESP_LOGI(TAG, "Uploading %zu bytes to %s", req->content_len, full_path);
    FILE *file = NULL;
    while (remaining > 0) {
        size_t target = remaining > buf_size ? buf_size : remaining;
        size_t filled = 0;
        int timeouts = 0;
        while (filled < target) {
            int received = httpd_req_recv(req, scratch + filled, target - filled);
            if (received == HTTPD_SOCK_ERR_TIMEOUT && timeouts < HTTP_SERVER_UPLOAD_RECV_RETRIES) {
                ++timeouts;
                continue;
            }
            if (received <= 0) {
                ESP_LOGE(TAG, "Receive failed for %s: error=%d remaining=%u", full_path, received, (unsigned)remaining);
                free(scratch);
                scratch = NULL;
                if (file) {
                    fclose(file);
                    file = NULL;
                    unlink(full_path);
                }
                bool timed_out = (received == HTTPD_SOCK_ERR_TIMEOUT);
                return upload_send_error(req,
                                         timed_out ? HTTPD_408_REQ_TIMEOUT : HTTPD_500_INTERNAL_SERVER_ERROR,
                                         timed_out ? "Upload timeout" : "Upload failed",
                                         remaining);
            }
            timeouts = 0;
            filled += (size_t)received;
            remaining -= (size_t)received;
        }
        if (!file) {
            // Delay file open until the first buffer is received so <=16 KiB uploads avoid Flash-write contention during RX.
            file = fopen(full_path, "wb");
            if (!file) {
                ESP_LOGE(TAG, "Failed to create %s: errno=%d", full_path, errno);
                free(scratch);
                scratch = NULL;
                return upload_send_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create file", remaining);
            }
        }
        size_t written = fwrite(scratch, 1, filled, file);
        if (written != filled) {
            ESP_LOGE(TAG, "Write failed for %s: written=%u expected=%u errno=%d",
                     full_path, (unsigned)written, (unsigned)filled, errno);
            free(scratch);
            scratch = NULL;
            fclose(file);
            file = NULL;
            unlink(full_path);
            return upload_send_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload failed", remaining);
        }
    }

    free(scratch);
    scratch = NULL;
    if (fclose(file) != 0) {
        file = NULL;
        ESP_LOGE(TAG, "Failed to close %s: errno=%d", full_path, errno);
        unlink(full_path);
        return upload_send_error(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload failed", 0);
    }
    file = NULL;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static int rmdir_recursive(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) {
        return -1;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[HTTP_SERVER_PATH_MAX];
        strlcpy(child, path, sizeof(child));
        strlcat(child, "/", sizeof(child));
        strlcat(child, entry->d_name, sizeof(child));

        struct stat st = {0};
        if (stat(child, &st) != 0) {
            closedir(dir);
            return -1;
        }

        int rc = S_ISDIR(st.st_mode) ? rmdir_recursive(child) : unlink(child);
        if (rc != 0) {
            closedir(dir);
            return -1;
        }
    }
    closedir(dir);
    return rmdir(path);
}

static esp_err_t files_delete_handler(httpd_req_t *req)
{
    char relative_path[HTTP_SERVER_PATH_MAX] = {0};
    if (http_server_query_get(req, "path", relative_path, sizeof(relative_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing path");
    }

    char recursive_str[8] = {0};
    http_server_query_get(req, "recursive", recursive_str, sizeof(recursive_str));
    bool recursive = (strcmp(recursive_str, "1") == 0 || strcmp(recursive_str, "true") == 0);

    char full_path[HTTP_SERVER_PATH_MAX];
    if (http_server_resolve_storage_path(relative_path, full_path, sizeof(full_path)) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    struct stat st = {0};
    if (stat(full_path, &st) != 0) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Path not found");
    }

    if (S_ISDIR(st.st_mode)) {
        if (recursive) {
            if (rmdir_recursive(full_path) != 0) {
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recursive delete failed");
            }
        } else {
            DIR *check_dir = opendir(full_path);
            if (check_dir) {
                bool has_children = false;
                struct dirent *de;
                while ((de = readdir(check_dir)) != NULL) {
                    if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0) {
                        has_children = true;
                        break;
                    }
                }
                closedir(check_dir);
                if (has_children) {
                    httpd_resp_set_type(req, "application/json");
                    httpd_resp_set_status(req, "409 Conflict");
                    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
                    return httpd_resp_sendstr(req, "{\"error\":\"directory_not_empty\",\"message\":\"Directory is not empty. Use recursive delete to remove all contents.\"}");
                }
            }
            if (rmdir(full_path) != 0) {
                return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Delete failed");
            }
        }
    } else {
        if (unlink(full_path) != 0) {
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Delete failed");
        }
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t files_mkdir_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    esp_err_t parse_err = http_server_parse_json_body(req, &root);
    if (parse_err != ESP_OK) {
        httpd_err_code_t code = (parse_err == ESP_ERR_TIMEOUT) ? HTTPD_408_REQ_TIMEOUT : HTTPD_400_BAD_REQUEST;
        esp_err_t resp_err = httpd_resp_send_err(req, code,
                                                 parse_err == ESP_ERR_TIMEOUT ? "Request timeout" : "Invalid JSON body");
        return (parse_err == ESP_ERR_TIMEOUT || parse_err == ESP_FAIL) ? ESP_FAIL : resp_err;
    }

    cJSON *path_item = cJSON_GetObjectItemCaseSensitive(root, "path");
    if (!cJSON_IsString(path_item) || !http_server_path_is_safe(path_item->valuestring)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    cJSON *rec_item = cJSON_GetObjectItemCaseSensitive(root, "recursive");
    const bool mk_recursive = cJSON_IsBool(rec_item) && cJSON_IsTrue(rec_item);

    char full_path[HTTP_SERVER_PATH_MAX];
    esp_err_t err = http_server_resolve_storage_path(path_item->valuestring, full_path, sizeof(full_path));
    cJSON_Delete(root);
    if (err != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid path");
    }

    if (mk_recursive) {
        char mkdir_buf[HTTP_SERVER_PATH_MAX];
        strlcpy(mkdir_buf, full_path, sizeof(mkdir_buf));
        if (mkdir_parents(mkdir_buf, 0775) != 0) {
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create directory");
        }
    } else if (ensure_directory(full_path, 0775) != 0) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create directory");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

esp_err_t http_server_register_files_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/api/files", .method = HTTP_GET, .handler = files_list_handler },
        { .uri = "/api/files", .method = HTTP_DELETE, .handler = files_delete_handler },
        { .uri = "/api/files/upload", .method = HTTP_POST, .handler = files_upload_handler },
        { .uri = "/api/files/mkdir", .method = HTTP_POST, .handler = files_mkdir_handler },
        { .uri = "/files/*", .method = HTTP_GET, .handler = file_download_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
