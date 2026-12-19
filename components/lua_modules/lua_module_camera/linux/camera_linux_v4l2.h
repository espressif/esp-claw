/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

int camera_linux_open(const char *path, int flags);
int camera_linux_close(int fd);
int camera_linux_ioctl(int fd, unsigned long req, void *arg);
void *camera_linux_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int camera_linux_munmap(void *addr, size_t len);

#ifdef __cplusplus
}
#endif
