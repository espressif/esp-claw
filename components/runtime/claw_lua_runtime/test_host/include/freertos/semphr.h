/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "freertos/queue.h"
typedef QueueHandle_t SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateCounting(unsigned maximum, unsigned initial);
#define vSemaphoreDelete(handle) vQueueDelete(handle)
#define xSemaphoreTake(handle, wait) xQueueReceive(handle, NULL, wait)
#define xSemaphoreGive(handle) xQueueSend(handle, NULL, 0)
