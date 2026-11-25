/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
static inline size_t esp_get_free_heap_size(void)
{
    return 7000000;
}

static inline size_t esp_get_minimum_free_heap_size(void)
{
    return 6000000;
}

void esp_restart(void);
void host_system_fire_timers(void);
unsigned host_system_pending_restarts(void);
unsigned host_system_restart_count(void);
