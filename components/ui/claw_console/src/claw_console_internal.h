/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include "claw_console.h"

/* Read raw bytes from stdin while remaining cancellable by console shutdown. */
ssize_t claw_console_read_raw(claw_console_handle_t handle, void *buffer, size_t size);
unsigned char claw_console_last_input(claw_console_handle_t handle);
bool claw_console_is_stopping(claw_console_handle_t handle);
