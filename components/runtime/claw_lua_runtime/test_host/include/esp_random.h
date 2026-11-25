/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>
uint32_t esp_random(void);

#include <stddef.h>
void esp_fill_random(void *bytes, size_t size);
