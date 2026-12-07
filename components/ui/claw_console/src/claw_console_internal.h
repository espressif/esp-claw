/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
#include "claw_console.h"

// Only the console worker may receive text; shutdown interrupts the receive loop.
esp_err_t claw_console_receive_text(claw_console_handle_t handle, int fd, size_t *bytes);
esp_err_t claw_console_file_register(claw_console_handle_t handle);
