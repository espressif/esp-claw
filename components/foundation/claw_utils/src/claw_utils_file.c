/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_utils_file.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dirent.h>

#include "esp_log.h"

#define CLAW_UTILS_FILE_MODE 0644
#define CLAW_UTILS_DIR_MODE 0755

#ifdef ESP_PLATFORM
#define file_stat stat // Firmware filesystems do not implement symbolic links.
#else
#define file_stat lstat
#endif

static const char *TAG = "claw_utils_file";
static const char s_temp_suffix[] = ".tmp";
static const char s_backup_suffix[] = ".bak";
static const char s_corrupt_suffix[] = ".corrupt";

static char *sibling_path(const char *path, const char *suffix, size_t suffix_size)
{
    size_t path_len = strlen(path);
    if (path_len > SIZE_MAX - suffix_size) {
        return NULL;
    }
    char *sibling = malloc(path_len + suffix_size);
    if (sibling) {
        memcpy(sibling, path, path_len);
        memcpy(sibling + path_len, suffix, suffix_size);
    }
    return sibling;
}

static int remove_if_exists(const char *path)
{
    return (remove(path) == 0 || errno == ENOENT) ? 0 : -1;
}

static void cleanup_temp_file(const char *path)
{
    if (remove_if_exists(path) != 0) {
        ESP_LOGW(TAG, "Failed to remove temp file %s errno=%d", path, errno);
    }
}

static esp_err_t restore_backup(const char *path, const char *backup_path)
{
    struct stat st;

    /* Skip write-path unlink/rename syscalls when no backup file exists. */
    if (stat(backup_path, &st) != 0) {
        if (errno == ENOENT) {
            return ESP_OK;
        }
        ESP_LOGE(TAG, "Failed to stat %s errno=%d", backup_path, errno);
        return ESP_FAIL;
    }
    if (stat(path, &st) == 0) {
        /* The live file was committed; a leftover backup is stale. */
        if (remove_if_exists(backup_path) != 0) {
            ESP_LOGW(TAG, "Failed to remove stale backup %s errno=%d", backup_path, errno);
        }
        return ESP_OK;
    }
    if (errno != ENOENT) {
        ESP_LOGE(TAG, "Failed to stat %s errno=%d", path, errno);
        return ESP_FAIL;
    }
    if (rename(backup_path, path) != 0 && errno != ENOENT) {
        ESP_LOGE(TAG, "Failed to restore backup %s errno=%d", backup_path, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static int write_all(int fd, const uint8_t *data, size_t size)
{
    while (size > 0) {
        ssize_t written = write(fd, data, size);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (written == 0) {
            errno = EIO;
            return -1;
        }
        data += written;
        size -= (size_t)written;
    }
    return 0;
}

/*
 * Uses POSIX descriptors instead of stdio: newlib's fclose() holds the global stdio lock across
 * the VFS close, which ESP-IDF shares with the env lock that FATFS timestamping may need.
 */
static esp_err_t write_temp_file(const char *temp_path, const void *data, size_t size)
{
    int fd = open(temp_path, O_WRONLY | O_CREAT | O_TRUNC, CLAW_UTILS_FILE_MODE);
    if (fd < 0) {
        ESP_LOGE(TAG, "Failed to open temp file %s errno=%d", temp_path, errno);
        return ESP_FAIL;
    }

    esp_err_t err = ESP_FAIL;
    if (write_all(fd, data, size) != 0) {
        ESP_LOGE(TAG, "Failed to write temp file %s errno=%d", temp_path, errno);
    } else if (fsync(fd) != 0) {
        ESP_LOGE(TAG, "Failed to sync temp file %s errno=%d", temp_path, errno);
    } else {
        err = ESP_OK;
    }
    if (close(fd) != 0) {
        ESP_LOGE(TAG, "Failed to close temp file %s errno=%d", temp_path, errno);
        err = ESP_FAIL;
    }
    return err;
}

/*
 * FATFS rename() fails with EEXIST instead of replacing the destination. Move the old file
 * aside first so a reset between the two renames can be recovered by restore_backup().
 */
static esp_err_t commit_temp_file(const char *temp_path, const char *path, const char *backup_path)
{
    if (rename(temp_path, path) == 0) {
        return ESP_OK;
    }
    if (errno != EEXIST && errno != ENOTEMPTY) {
        ESP_LOGE(TAG, "Failed to replace %s errno=%d", path, errno);
        return ESP_FAIL;
    }
    if (remove_if_exists(backup_path) != 0 || rename(path, backup_path) != 0) {
        ESP_LOGE(TAG, "Failed to back up %s errno=%d", path, errno);
        return ESP_FAIL;
    }
    if (rename(temp_path, path) != 0) {
        ESP_LOGE(TAG, "Failed to replace %s errno=%d", path, errno);
        if (rename(backup_path, path) != 0) {
            ESP_LOGE(TAG, "Failed to roll back %s errno=%d", path, errno);
        }
        return ESP_FAIL;
    }
    /* Best effort: a stale backup is removed by the next restore_backup(). */
    if (remove_if_exists(backup_path) != 0) {
        ESP_LOGW(TAG, "Failed to remove backup %s errno=%d", backup_path, errno);
    }
    return ESP_OK;
}

esp_err_t claw_utils_file_restore_backup(const char *path)
{
    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    char *backup_path = sibling_path(path, s_backup_suffix, sizeof(s_backup_suffix));
    if (!backup_path) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = restore_backup(path, backup_path);
    free(backup_path);
    return err;
}

esp_err_t claw_utils_file_make_parent_dirs(const char *path)
{
    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    char *parent = strdup(path);
    if (!parent) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    struct stat st;
    for (char *p = parent + 1; *p && err == ESP_OK; ++p) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        // FATFS mount roots reject mkdir with EINVAL, so only create components that are missing.
        if (stat(parent, &st) != 0 &&
                (errno != ENOENT || (mkdir(parent, CLAW_UTILS_DIR_MODE) != 0 && errno != EEXIST) || stat(parent, &st) != 0)) {
            ESP_LOGE(TAG, "Failed to create directory %s errno=%d", parent, errno);
            err = ESP_FAIL;
        } else if (!S_ISDIR(st.st_mode)) {
            ESP_LOGE(TAG, "%s is not a directory", parent);
            err = ESP_FAIL;
        }
        *p = '/';
    }
    free(parent);
    return err;
}

esp_err_t claw_utils_file_quarantine(const char *path)
{
    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    char *corrupt_path = sibling_path(path, s_corrupt_suffix, sizeof(s_corrupt_suffix));
    if (!corrupt_path) {
        return ESP_ERR_NO_MEM;
    }
    // FATFS rename does not replace an existing destination.
    esp_err_t err = ESP_OK;
    if (remove_if_exists(corrupt_path) != 0 || rename(path, corrupt_path) != 0) {
        ESP_LOGE(TAG, "Failed to move %s aside errno=%d", path, errno);
        err = ESP_FAIL;
    } else {
        ESP_LOGE(TAG, "Unusable %s moved to %s", path, corrupt_path);
    }
    free(corrupt_path);
    return err;
}

esp_err_t claw_utils_file_write_atomic(const char *path, const void *data, size_t size)
{
    if (!path || !path[0] || (!data && size > 0)) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ESP_ERR_NO_MEM;
    char *temp_path = sibling_path(path, s_temp_suffix, sizeof(s_temp_suffix));
    char *backup_path = sibling_path(path, s_backup_suffix, sizeof(s_backup_suffix));
    if (!temp_path || !backup_path) {
        goto done;
    }

    /* Never discard the only intact copy left behind by an interrupted replace. */
    err = restore_backup(path, backup_path);
    if (err != ESP_OK) {
        goto done;
    }
    err = write_temp_file(temp_path, data, size);
    if (err == ESP_OK) {
        err = commit_temp_file(temp_path, path, backup_path);
    }
    if (err != ESP_OK) {
        cleanup_temp_file(temp_path);
    }

done:
    free(backup_path);
    free(temp_path);
    return err;
}

FILE *claw_utils_file_create_exclusive(const char *path)
{
    if (!path || !path[0]) {
        errno = EINVAL;
        return NULL;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, CLAW_UTILS_FILE_MODE);
    if (fd < 0) {
        return NULL;
    }
    FILE *file = fdopen(fd, "w");
    if (!file) {
        int saved = errno;
        close(fd);
        unlink(path);
        errno = saved;
    }
    return file;
}

/* Walk a directory tree iteratively with at most one open DIR handle at a time. */
static esp_err_t remove_tree(const char *root, unsigned max_depth, bool keep_directory)
{
    size_t root_len = strlen(root);
    while (root_len > 1 && root[root_len - 1] == '/') {
        --root_len;
    }
    char *path = malloc(root_len + 1);
    if (!path) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(path, root, root_len);
    path[root_len] = '\0';

    struct stat st;
    if (file_stat(path, &st)) {
        esp_err_t err = errno == ENOENT ? ESP_OK : ESP_FAIL;
        free(path);
        return err;
    }
    if (!S_ISDIR(st.st_mode)) {
        esp_err_t err = keep_directory ? ESP_ERR_INVALID_STATE : (unlink(path) ? ESP_FAIL : ESP_OK);
        free(path);
        return err;
    }

    size_t capacity = root_len + 1;
    unsigned depth = 0;
    bool skip_stat = true;
    esp_err_t err = ESP_OK;
    while (err == ESP_OK) {
        if (!skip_stat && file_stat(path, &st)) {
            if (errno != ENOENT) {
                err = ESP_FAIL;
                break;
            }
        } else if (!skip_stat && !S_ISDIR(st.st_mode)) {
            if (unlink(path) != 0) {
                err = ESP_FAIL;
                break;
            }
        } else {
            skip_stat = false;
            if (depth > max_depth) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            DIR *dir = opendir(path);
            if (!dir) {
                if (errno != ENOENT) {
                    err = ESP_FAIL;
                    break;
                }
            } else {
                struct dirent *item;
                do {
                    errno = 0;
                    item = readdir(dir);
                } while (item && (!strcmp(item->d_name, ".") || !strcmp(item->d_name, "..")));
                bool descend = item != NULL;
                int read_errno = errno;
                if (descend) {
                    size_t parent_len = strlen(path);
                    size_t name_len = strlen(item->d_name);
                    size_t needed = parent_len + name_len + 2;
                    if (needed > capacity) {
                        char *grown = realloc(path, needed);
                        if (!grown) {
                            (void)closedir(dir);
                            err = ESP_ERR_NO_MEM;
                            break;
                        }
                        path = grown;
                        capacity = needed;
                    }
                    bool need_slash = parent_len > 0 && path[parent_len - 1] != '/';
                    if (need_slash) {
                        path[parent_len++] = '/';
                    }
                    memcpy(path + parent_len, item->d_name, name_len + 1);
                    if (closedir(dir) != 0) {
                        err = ESP_FAIL;
                        break;
                    }
                    ++depth;
                    continue;
                }
                if (closedir(dir) != 0 || read_errno != 0) {
                    err = ESP_FAIL;
                    break;
                }
                if (!(depth == 0 && keep_directory) && rmdir(path) != 0) {
                    err = ESP_FAIL;
                    break;
                }
            }
        }
        skip_stat = false;
        if (depth == 0) {
            break;
        }
        char *slash = strrchr(path, '/');
        if (!slash) {
            break;
        }
        if (slash == path) {
            slash[1] = '\0';
        } else {
            *slash = '\0';
        }
        --depth;
    }
    free(path);
    path = NULL;
    return err;
}

esp_err_t claw_utils_file_remove_tree(const char *path, unsigned max_depth)
{
    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return remove_tree(path, max_depth, false);
}

esp_err_t claw_utils_file_clear_directory(const char *path, unsigned max_depth)
{
    if (!path || !path[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    return remove_tree(path, max_depth, true);
}
