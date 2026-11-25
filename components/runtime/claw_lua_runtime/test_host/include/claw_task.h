/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdint.h>
#include <unistd.h>
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *);
typedef enum { CLAW_TASK_STACK_INTERNAL_ONLY, CLAW_TASK_STACK_PREFER_PSRAM, CLAW_TASK_STACK_PSRAM_ONLY } claw_task_stack_policy_t;
typedef struct {
    const char *name;
    uint32_t stack_size;
    UBaseType_t priority;
    BaseType_t core_id;
    claw_task_stack_policy_t stack_policy;
} claw_task_config_t;
#define pdPASS 1
#define tskNO_AFFINITY -1
#define pdMS_TO_TICKS(ms) (ms)
#define vTaskDelay(ms) usleep((ms) * 1000)
BaseType_t claw_task_create(const claw_task_config_t *, TaskFunction_t, void *, TaskHandle_t *);
void claw_task_delete(TaskHandle_t);
