/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_scheduler.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CLAW_SCHEDULER_STATE_KEY_SUFFIX       ".state"
#define CLAW_SCHEDULER_PATH_BUF_LEN           224
#define CLAW_SCHEDULER_DEFAULT_TICK_MS        1000
#define CLAW_SCHEDULER_DEFAULT_MAX_ITEMS      32
#define CLAW_SCHEDULER_DEFAULT_STACK          6144
#define CLAW_SCHEDULER_DEFAULT_PRIORITY       5

typedef struct {
    bool occupied;
    bool publishing;
    bool completion_received, paused_after_fire;
    esp_err_t completion_result;
    char pending_event_id[48];
    claw_scheduler_item_t item;
    claw_scheduler_status_t status;
    int64_t next_fire_ms;
    int64_t last_fire_ms;
    int64_t last_success_ms;
    int run_count;
    int missed_count;
    esp_err_t last_error_code;
} claw_scheduler_entry_t;

int64_t claw_scheduler_now_ms(void);
bool claw_scheduler_payload_valid(const char *json);
esp_err_t claw_scheduler_build_state_path(const char *schedules_path, char *out_path, size_t out_path_size);
void claw_scheduler_apply_defaults(claw_scheduler_item_t *item);
esp_err_t claw_scheduler_validate_item(const claw_scheduler_item_t *item);
esp_err_t claw_scheduler_compute_next_fire(const claw_scheduler_item_t *item,
                                          int64_t anchor_ms,
                                          int run_count,
                                          int64_t *out_next_fire_ms);
esp_err_t claw_scheduler_load_items(const char *path,
                                   claw_scheduler_item_t *items,
                                   size_t max_items,
                                   size_t *out_count);
esp_err_t claw_scheduler_parse_item_json_string(const char *json, claw_scheduler_item_t *item);
esp_err_t claw_scheduler_save_items(const char *path,
                                   const claw_scheduler_entry_t *entries,
                                   size_t entry_count);
esp_err_t claw_scheduler_load_state(const char *path,
                                   claw_scheduler_entry_t *entries,
                                   size_t entry_count);
esp_err_t claw_scheduler_save_state(const char *path,
                                   const claw_scheduler_entry_t *entries,
                                   size_t entry_count);
esp_err_t claw_scheduler_build_aux_path(const char *path,
                                       const char *suffix,
                                       char *out_path,
                                       size_t out_path_size);
esp_err_t claw_scheduler_entry_to_json(const claw_scheduler_entry_t *entry,
                                      bool include_item,
                                      cJSON **out_json);
