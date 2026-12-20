/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#include "audio_source.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    audio_source_t base;
    char *path;
    int fd;
    uint64_t total_size;
} file_source_t;

static esp_err_t file_open(audio_source_t *base, int64_t offset)
{
    file_source_t *s = (file_source_t *)base;
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    atomic_store(&s->base.aborted, false);
    s->base.error_kind = AUDIO_PLAYBACK_ERR_NONE;
    s->base.error_code = ESP_OK;
    s->base.http_status = 0;

    int fd = open(s->path, O_RDONLY);
    if (fd < 0) {
        s->base.error_kind = AUDIO_PLAYBACK_ERR_IO;
        s->base.error_code = errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
        return s->base.error_code;
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        s->total_size = (uint64_t)st.st_size;
    } else {
        s->total_size = 0;
    }
    if (offset > 0 && lseek(fd, (off_t)offset, SEEK_SET) < 0) {
        close(fd);
        s->base.error_kind = AUDIO_PLAYBACK_ERR_IO;
        s->base.error_code = ESP_FAIL;
        return ESP_FAIL;
    }
    s->fd = fd;
    return ESP_OK;
}

static int file_read(audio_source_t *base, void *buf, size_t size)
{
    file_source_t *s = (file_source_t *)base;
    if (s->fd < 0 || !buf || size == 0) {
        return -1;
    }
    size_t total = 0;
    uint8_t *dst = buf;
    while (total < size && !atomic_load(&s->base.aborted)) {
        ssize_t n = read(s->fd, dst + total, size - total);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            s->base.error_kind = AUDIO_PLAYBACK_ERR_IO;
            s->base.error_code = ESP_FAIL;
            return -1;
        }
        if (n == 0) {
            return (int)total;
        }
        total += (size_t)n;
    }
    if (atomic_load(&s->base.aborted)) {
        s->base.error_kind = AUDIO_PLAYBACK_ERR_CANCELLED;
        s->base.error_code = ESP_ERR_INVALID_STATE;
        return -1;
    }
    return (int)total;
}

static int file_seek(audio_source_t *base, int64_t position)
{
    file_source_t *s = (file_source_t *)base;
    if (s->fd < 0 || position < 0 || atomic_load(&s->base.aborted)) {
        return -1;
    }
    return lseek(s->fd, (off_t)position, SEEK_SET) < 0 ? -1 : 0;
}

static uint64_t file_size(audio_source_t *base)
{
    return ((file_source_t *)base)->total_size;
}

static void file_abort(audio_source_t *base)
{
    atomic_store(&base->aborted, true);
}

static void file_close(audio_source_t *base)
{
    file_source_t *s = (file_source_t *)base;
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
}

static void file_destroy(audio_source_t *base)
{
    file_source_t *s = (file_source_t *)base;
    file_close(base);
    free(s->path);
    s->path = NULL;
    free(s);
}

static const audio_source_ops_t s_file_ops = {
    .open = file_open,
    .read = file_read,
    .seek = file_seek,
    .size = file_size,
    .abort = file_abort,
    .close = file_close,
    .destroy = file_destroy,
};

esp_err_t audio_source_file_create(const char *uri, audio_source_t **out)
{
    if (!uri || !uri[0] || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    const char *path = uri;
    if (strncmp(uri, "file://", 7) == 0) {
        path = uri + 7;
    }
    if (path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }

    file_source_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    s->base.ops = &s_file_ops;
    s->fd = -1;
    s->path = strdup(path);
    if (!s->path) {
        free(s);
        return ESP_ERR_NO_MEM;
    }
    *out = &s->base;
    return ESP_OK;
}
