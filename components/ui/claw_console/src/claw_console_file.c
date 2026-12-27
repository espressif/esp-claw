/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_console_internal.h"
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "claw_paths.h"
#include "claw_utils_file.h"
#include "esp_console.h"

#define FILE_PATH_BYTES 512
#define FILE_READ_BUFFER_BYTES 256
#define FILE_TEXT_BUFFER_BYTES 256
#define FILE_TEXT_CANCEL 3
#define FILE_TEXT_SAVE 4
#define FILE_CREATE_MODE 0600
#define FILE_TEMP_SUFFIX ".cli-tmp"
#define FILE_BACKUP_SUFFIX ".cli-bak"

static bool file_path(const char *input, char *path, size_t capacity)
{
    const char *root = claw_paths_get(CLAW_PATH_DATA);
    if (!root || !root[0]) {
        return false;
    }
    size_t root_length = strlen(root);
    const char *relative = input;
    if (input[0] == '/') {
        if (strncmp(input, root, root_length) || input[root_length] != '/') {
            return false;
        }
        relative = input + root_length + 1;
    }
    // Reject traversal and FAT aliases before joining the writable root.
    const char *segment = relative;
    for (const char *p = relative;; ++p) {
        if (*p == '/' || !*p) {
            size_t length = (size_t)(p - segment);
            if (!length || segment[0] == '.' || p[-1] == '.' || p[-1] == ' ') {
                return false;
            }
            if (!*p) {
                break;
            }
            segment = p + 1;
        } else if ((unsigned char) * p < ' ' || *p == '\\' || *p == '~' || *p == ':' || *p == 127) {
            return false;
        }
    }
    return claw_paths_join(CLAW_PATH_DATA, relative, path, capacity) == ESP_OK;
}

static bool path_missing(const char *path)
{
    struct stat st;
    return stat(path, &st) != 0 && errno == ENOENT;
}

static esp_err_t receive_text(claw_console_handle_t h, int fd, size_t *bytes)
{
    unsigned char buffer[FILE_TEXT_BUFFER_BYTES];
    size_t used = 0;
    bool skip_lf = claw_console_last_input(h) == '\r';
    esp_err_t result = ESP_OK;
    *bytes = 0;
    while (!claw_console_is_stopping(h)) {
        unsigned char ch;
        if (claw_console_read_raw(h, &ch, 1) != 1) {
            return claw_console_is_stopping(h) ? ESP_ERR_INVALID_STATE : ESP_FAIL;
        }
        if (ch == FILE_TEXT_CANCEL) {
            return ESP_ERR_INVALID_STATE;
        }
        bool done = ch == FILE_TEXT_SAVE;
        if (!done && result == ESP_OK) {
            if (ch == '\n' && skip_lf) {
                skip_lf = false;
                continue;
            }
            skip_lf = ch == '\r';
            buffer[used++] = skip_lf ? '\n' : ch;
        }
        if (result == ESP_OK && (done || used == sizeof(buffer))) {
            size_t offset = 0;
            while (offset < used) {
                ssize_t written = write(fd, buffer + offset, used - offset);
                if (written < 0 && errno == EINTR) {
                    continue;
                }
                if (written <= 0) {
                    result = ESP_FAIL;
                    // Drain the paste so its tail cannot execute as console commands.
                    puts("Write failed; discard input until Ctrl-D or Ctrl-C.");
                    break;
                }
                offset += (size_t)written;
            }
            *bytes += offset;
            used = 0;
        }
        if (done) {
            return result;
        }
    }
    return ESP_ERR_INVALID_STATE;
}

static int file_read(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        printf("Cannot read file: %s\n", strerror(errno));
        return 1;
    }
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    unsigned char buffer[FILE_READ_BUFFER_BYTES];
    // Stream without adding headers, line numbers or a trailing newline.
    while (ok) {
        ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            ok = count == 0;
            break;
        }
        ok = fwrite(buffer, 1, (size_t)count, stdout) == (size_t)count;
    }
    if (close(fd) != 0) {
        ok = false;
    }
    fd = -1;
    if (fflush(stdout) != 0) {
        ok = false;
    }
    if (!ok) {
        puts("File read/output failed; expected a readable regular file.");
    }
    return ok ? 0 : 1;
}

static int file_command(void *ctx, int argc, char **argv)
{
    char path[FILE_PATH_BYTES - sizeof(FILE_BACKUP_SUFFIX)], temporary[FILE_PATH_BYTES], backup[FILE_PATH_BYTES];
    if (argc != 3 || (strcmp(argv[1], "write") && strcmp(argv[1], "read")) ||
            !file_path(argv[2], path, sizeof(path))) {
        puts("Usage: file <read|write> <DATA-relative or absolute DATA path>");
        return 1;
    }
    if (!strcmp(argv[1], "read")) {
        return file_read(path);
    }
    snprintf(temporary, sizeof(temporary), "%s%s", path, FILE_TEMP_SUFFIX);
    snprintf(backup, sizeof(backup), "%s%s", path, FILE_BACKUP_SUFFIX);
    struct stat st;
    bool exists = stat(path, &st) == 0;
    if ((exists && !S_ISREG(st.st_mode)) || (!exists && errno != ENOENT) || !path_missing(backup)) {
        puts("Invalid destination or existing .cli-bak; recover the backup before writing.");
        return 1;
    }
    if (claw_utils_file_make_parent_dirs(path) != ESP_OK) {
        puts("Cannot create parent directory.");
        return 1;
    }
    int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, FILE_CREATE_MODE);
    if (fd < 0) {
        puts("Cannot create temporary file; remove stale .cli-tmp before retrying.");
        return 1;
    }
    puts("Paste text (no echo). Ctrl-D saves; Ctrl-C cancels. CR/CRLF become LF.");
    fflush(stdout);
    size_t bytes = 0;
    esp_err_t result = receive_text(ctx, fd, &bytes);
    if (result == ESP_OK && fsync(fd) != 0) {
        result = ESP_FAIL;
    }
    if (close(fd) != 0) {
        result = ESP_FAIL;
    }
    fd = -1;
    bool moved_old = false;
    if (result == ESP_OK) {
        // FAT cannot overwrite on rename. Preserve the original until commit succeeds.
        if (exists) {
            moved_old = rename(path, backup) == 0;
            if (!moved_old) {
                result = ESP_FAIL;
            }
        }
        if (result == ESP_OK && rename(temporary, path) != 0) {
            result = ESP_FAIL;
            if (moved_old && rename(backup, path) != 0) {
                printf("Restore failed; original retained at %s\n", backup);
            }
        } else if (result == ESP_OK && moved_old && unlink(backup) != 0) {
            printf("Saved, but old backup requires cleanup: %s\n", backup);
        }
    }
    if (result != ESP_OK) {
        if (unlink(temporary) != 0) {
            printf("Temporary file requires cleanup: %s\n", temporary);
        }
        puts(result == ESP_ERR_INVALID_STATE ? "Cancelled; destination unchanged." : "File write failed.");
        return 1;
    }
    printf("Saved %s (%zu bytes).\n", path, bytes);
    return 0;
}

esp_err_t claw_console_file_register(claw_console_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_console_cmd_t cmd = {
        .command = "file",
        .help = "file read <path>: print DATA text. file write <path>: paste text; Ctrl-D saves, Ctrl-C cancels. Stop readers before replacing.",
        .func_w_context = file_command,
        .context = handle,
    };
    return esp_console_cmd_register(&cmd);
}
