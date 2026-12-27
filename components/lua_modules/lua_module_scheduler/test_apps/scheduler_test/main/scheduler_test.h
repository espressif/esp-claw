/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "claw_lua_runtime.h"
#include "claw_scheduler.h"
#include "claw_service_ref.h"

#define SCHEDULER_TEST_PATH_BYTES 256
#define SCHEDULER_TEST_EVENT_ID   48
#define SCHEDULER_TEST_TICK_MS    10
#define SCHEDULER_TEST_STOP_MS    2000
#define SCHEDULER_TEST_LUA_STOP_MS 3000
// Wall clock at the start of every case: 2026-11-12 10:08:43 UTC.
#define SCHEDULER_TEST_EPOCH_MS   INT64_C(1794538123000)

typedef struct {
    claw_scheduler_config_t config;  /*!< Defaults for every case; publish goes to the probe below */
    claw_scheduler_handle_t service; /*!< Scheduler under test; teardown deletes it */
    claw_lua_runtime_handle_t runtime;     /*!< Optional Lua runtime; teardown stops it before the scheduler */
    claw_service_ref_handle_t reference;   /*!< Optional scheduler reference borrowed by the Lua module */
    char path[SCHEDULER_TEST_PATH_BYTES];
    char backup[SCHEDULER_TEST_PATH_BYTES];
    char corrupt[SCHEDULER_TEST_PATH_BYTES];
    char results[SCHEDULER_TEST_PATH_BYTES];
    atomic_uint publications;
    atomic_bool block_publish;
    atomic_bool complete_inline;
    atomic_int publish_result;
    char pending_id[SCHEDULER_TEST_EVENT_ID];
} scheduler_test_fixture_t;

extern scheduler_test_fixture_t g_scheduler_test;

/* Move the wall clock seen by the scheduler; time does not advance on its own. */
void scheduler_test_advance_ms(int64_t delta_ms);

/* Let the scheduler task run a few ticks. */
void scheduler_test_settle(void);

void scheduler_test_wait_publications(unsigned expected);

/* Make every scheduler NVS commit fail until cleared. */
void scheduler_test_fail_commit(bool fail);

/* Make rename() fail so definition writes cannot be committed. */
void scheduler_test_fail_rename(bool fail);

/* Overwrite every persisted runtime state blob with garbage of the same size. */
void scheduler_test_corrupt_state(void);

void scheduler_test_put_file(const char *path, const char *text);

void scheduler_test_parse(const char *json, claw_scheduler_item_t *item);

void scheduler_test_create(void);

void scheduler_test_delete(void);
