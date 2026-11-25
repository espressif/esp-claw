/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "freertos/FreeRTOS.h"
#ifndef configUSE_TRACE_FACILITY
#define configUSE_TRACE_FACILITY 0
#endif
#define portNUM_PROCESSORS 2
typedef unsigned StackType_t;
typedef enum {eRunning, eReady, eBlocked, eSuspended, eDeleted, eInvalid} eTaskState;
typedef struct {
    const char *pcTaskName;
    unsigned xTaskNumber, uxCurrentPriority, uxBasePriority, usStackHighWaterMark, ulRunTimeCounter;
    eTaskState eCurrentState;
} TaskStatus_t;
static inline TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return (void *)1;
}

static inline UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    (void)task;
    return 1024;
}

static inline const char *pcTaskGetName(TaskHandle_t task)
{
    (void)task;
    return "host_task";
}

static inline unsigned uxTaskPriorityGet(TaskHandle_t task)
{
    (void)task;
    return 5;
}

static inline unsigned uxTaskGetNumberOfTasks(void)
{
    return 2;
}

static inline unsigned uxTaskGetSystemState(TaskStatus_t *tasks, unsigned count, uint32_t *total)
{
    (void)count; if (total) {
        * total = 100;
    }
    tasks[0] = (TaskStatus_t) {
        .pcTaskName = "IDLE0", .eCurrentState = eReady, .ulRunTimeCounter = 30
    };
    tasks[1] = (TaskStatus_t) {
        .pcTaskName = "agent", .eCurrentState = eRunning, .ulRunTimeCounter = 70
    }; return 2;
}
