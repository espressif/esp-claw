/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "esp_err.h"
esp_err_t esp_stdio_install_io_driver(void);
void esp_stdio_uninstall_io_driver(void);
