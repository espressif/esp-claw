/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Memory placement policy for a FreeRTOS task stack
 */
typedef enum {
    CLAW_TASK_STACK_INTERNAL_ONLY = 0, /*!< Always allocate the task stack in internal RAM */
    CLAW_TASK_STACK_PREFER_PSRAM,      /*!< Allocate in PSRAM when available, otherwise fall back to internal RAM */
    CLAW_TASK_STACK_PSRAM_ONLY,        /*!< Require PSRAM for the task stack; fail if PSRAM is unavailable */
} claw_task_stack_policy_t;

/**
 * @brief Task creation parameters passed to claw_task_create()
 */
typedef struct {
    const char *name;                      /*!< Non-empty task name */
    uint32_t stack_size;                   /*!< Task stack size in bytes (must be non-zero) */
    UBaseType_t priority;                  /*!< FreeRTOS task priority */
    BaseType_t core_id;                    /*!< CPU core affinity or tskNO_AFFINITY */
    claw_task_stack_policy_t stack_policy; /*!< Stack memory placement policy */
} claw_task_config_t;

/**
 * @brief Create a FreeRTOS task with stack memory chosen by policy
 *
 * @note Delete tasks created by this function with claw_task_delete().
 *
 * @param[in]  config       Task configuration
 * @param[in]  task_func    Task entry function
 * @param[in]  arg          Argument passed to task_func
 * @param[out] task_handle  Optional pointer receiving the created task handle, may be NULL
 *
 * @return
 *       - pdPASS                                Task created successfully
 *       - errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY Invalid config/task_func, PSRAM unavailable for PSRAM_ONLY, or allocation failed
 *       - Others                                Error from xTaskCreatePinnedToCoreWithCaps()
 */
BaseType_t claw_task_create(const claw_task_config_t *config,
                            TaskFunction_t task_func,
                            void *arg,
                            TaskHandle_t *task_handle);

/**
 * @brief Delete a task created by claw_task_create() and release its stack memory
 *
 * @param[in] task_handle  Task handle to delete, or NULL to delete the calling task
 */
void claw_task_delete(TaskHandle_t task_handle);

#ifdef __cplusplus
}
#endif
