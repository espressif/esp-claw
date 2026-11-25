/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/queue.h>
#include "freertos/task.h"
#include "freertos/semphr.h"
#define xSemaphoreCreateBinary() xSemaphoreCreateCounting(1, 0)
#ifndef SLIST_FOREACH_SAFE
#define SLIST_FOREACH_SAFE(var, head, field, tmp) \
    for ((var)=SLIST_FIRST(head); (var) && ((tmp)=SLIST_NEXT(var,field),1); (var)=(tmp))
#endif
#define CONFIG_MCP_TRANSPORT_HTTP_CLIENT 0
#define CONFIG_MCP_TASK_POLL_INTERVAL_MS 1000
#define CONFIG_MCP_TOOLLIST_MAX_SIZE 32768
#define CONFIG_MCP_TOOLCALL_STACK_SIZE 4096
#define CONFIG_MCP_TASKS_LIST_MAX_COUNT 16
#define CONFIG_MCP_TOOL_RESULT_BLOB_MAX_LEN 32768
#define CONFIG_MCP_TOOL_RESULT_TEXT_MAX_LEN 32768
#define CONFIG_MCP_RESOURCE_SUBSCRIPTIONS_MAX 64
#define tskIDLE_PRIORITY 0
void esp_fill_random(void *data, size_t size);
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack, void *ctx, unsigned priority, TaskHandle_t *out);
void vTaskDelete(TaskHandle_t task);
unsigned host_http_calls(void);
unsigned host_http_active(void);
void host_http_pause(bool pause);
bool host_http_started(void);
