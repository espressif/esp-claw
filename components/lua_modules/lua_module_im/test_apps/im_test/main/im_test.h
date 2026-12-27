/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "agent_host.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define IM_TEST_PATH_BYTES 192

/* Per-case Agent Host behavior; the wrapped agent_host_session_* calls dispatch here. */
typedef struct {
    esp_err_t (*create)(agent_host_handle_t host, claw_agent_session_persistence_t persistence, uint32_t *out_id);
    esp_err_t (*open)(agent_host_handle_t host, const claw_execution_context_t *ctx, uint32_t id);
    esp_err_t (*remove)(agent_host_handle_t host, uint32_t id);
    esp_err_t (*list)(agent_host_handle_t host, uint32_t *ids, size_t capacity, size_t *count);
} im_test_agent_ops_t;

typedef struct {
    void (*run)(void *arg);
    void *arg;
    StaticSemaphore_t done_storage;
    SemaphoreHandle_t done;
} im_test_task_t;

void im_test_set_agent(const im_test_agent_ops_t *ops);

/* Make nvs_commit() fail with ESP_FAIL while set; cleared by every case setup. */
void im_test_fail_nvs_commit(bool fail);

void im_test_join_path(char *out, const char *name);

void im_test_sleep_ms(uint32_t ms);

void im_test_task_start(im_test_task_t *task, void (*run)(void *arg), void *arg);

void im_test_task_join(im_test_task_t *task);
