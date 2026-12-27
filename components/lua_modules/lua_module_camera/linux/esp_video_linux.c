/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <sys/mman.h>

#include "camera_linux_v4l2.h"
#include "esp_video_device.h"

__attribute__((weak)) esp_err_t esp_video_get_capture_device_count(size_t *count)
{
    if (count != NULL) {
        *count = 0;
    }
    return ESP_OK;
}

__attribute__((weak)) esp_err_t esp_video_get_capture_device_info(size_t index, esp_video_capture_device_info_t *info)
{
    (void)index;
    (void)info;
    return ESP_ERR_NOT_FOUND;
}

__attribute__((weak)) int camera_linux_open(const char *path, int flags)
{
    (void)path;
    (void)flags;
    errno = ENOENT;
    return -1;
}

__attribute__((weak)) int camera_linux_close(int fd)
{
    (void)fd;
    errno = EBADF;
    return -1;
}

__attribute__((weak)) int camera_linux_ioctl(int fd, unsigned long req, void *arg)
{
    (void)fd;
    (void)req;
    (void)arg;
    errno = ENOTTY;
    return -1;
}

__attribute__((weak)) void *camera_linux_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    (void)addr;
    (void)len;
    (void)prot;
    (void)flags;
    (void)fd;
    (void)off;
    errno = ENODEV;
    return MAP_FAILED;
}

__attribute__((weak)) int camera_linux_munmap(void *addr, size_t len)
{
    (void)addr;
    (void)len;
    return 0;
}
