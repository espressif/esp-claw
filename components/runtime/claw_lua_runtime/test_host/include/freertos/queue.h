/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
#include "freertos/FreeRTOS.h"
typedef struct host_queue_t *QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned depth, size_t item_size);
void vQueueDelete(QueueHandle_t handle);
BaseType_t xQueueSend(QueueHandle_t handle, const void *data, TickType_t wait);
BaseType_t xQueueReceive(QueueHandle_t handle, void *data, TickType_t wait);
unsigned uxQueueMessagesWaiting(QueueHandle_t handle);
