/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>

#include "scheduler_test.h"
#include "unity.h"

#define ONCE_DELAY_MS     10000
#define TICK_INTERVAL_MS  100
#define PAUSED_ADVANCE_MS 500
#define MISSED_ADVANCE_MS 1000

static claw_scheduler_snapshot_t snapshot_of(const char *id)
{
    claw_scheduler_snapshot_t snapshot;
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_get_snapshot(g_scheduler_test.service, id, &snapshot));
    return snapshot;
}

TEST_CASE("once schedules wait for valid time and keep the durable definition authoritative", "[scheduler]")
{
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    TEST_ASSERT_NOT_NULL(item);
    scheduler_test_create();
    claw_scheduler_handle_t service = g_scheduler_test.service;
    scheduler_test_parse("{\"id\":\"once\",\"kind\":\"once\",\"start_at_ms\":\"1794538133000\"}", item);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_add(service, item));
    free(item);
    TEST_ASSERT_TRUE(snapshot_of("once").next_fire_ms == -1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_handle_time_sync(service));
    TEST_ASSERT_TRUE(snapshot_of("once").next_fire_ms == SCHEDULER_TEST_EPOCH_MS + ONCE_DELAY_MS);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_pause(service, "once"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_resume(service, "once"));
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_SCHEDULED, snapshot_of("once").status);

    // A failed state commit leaves RAM unchanged, while the definition write still succeeds.
    scheduler_test_fail_commit(true);
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_scheduler_pause(service, "once"));
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_SCHEDULED, snapshot_of("once").status);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_enable(service, "once", false));
    scheduler_test_fail_commit(false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_enable(service, "once", true));

    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_trigger_now(service, "once"));
    claw_scheduler_snapshot_t fired = snapshot_of("once");
    TEST_ASSERT_EQUAL(1, fired.run_count);
    TEST_ASSERT_TRUE(fired.next_fire_ms == -1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_reload(service));
    TEST_ASSERT_TRUE(snapshot_of("once").next_fire_ms == -1);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_remove(service, "once"));
}

TEST_CASE("interval publication blocks stop, records failures and counts missed runs", "[scheduler]")
{
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    TEST_ASSERT_NOT_NULL(item);
    scheduler_test_create();
    claw_scheduler_handle_t service = g_scheduler_test.service;
    scheduler_test_parse("{\"id\":\"tick\",\"kind\":\"interval\",\"interval_ms\":100}", item);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_add(service, item));
    free(item);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_pause(service, "tick"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_trigger_now(service, "tick"));
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_PAUSED, snapshot_of("tick").status);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_resume(service, "tick"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_start(service));
    unsigned before = atomic_load(&g_scheduler_test.publications);

    // A publication in progress keeps the worker busy.
    atomic_store(&g_scheduler_test.block_publish, true);
    scheduler_test_advance_ms(TICK_INTERVAL_MS);
    scheduler_test_wait_publications(before + 1);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_scheduler_stop(service, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_scheduler_delete(service));
    atomic_store(&g_scheduler_test.block_publish, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_stop(service, SCHEDULER_TEST_STOP_MS));
    TEST_ASSERT_EQUAL(2, snapshot_of("tick").run_count);

    // A failed publication parks the schedule in ERROR until resumed, even across reload and time sync.
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_start(service));
    atomic_store(&g_scheduler_test.publish_result, ESP_FAIL);
    scheduler_test_advance_ms(TICK_INTERVAL_MS);
    scheduler_test_wait_publications(before + 2);
    scheduler_test_settle();
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_ERROR, snapshot_of("tick").status);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_reload(service));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_handle_time_sync(service));
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_ERROR, snapshot_of("tick").status);
    scheduler_test_advance_ms(PAUSED_ADVANCE_MS);
    scheduler_test_settle();
    TEST_ASSERT_EQUAL(before + 2, atomic_load(&g_scheduler_test.publications));
    atomic_store(&g_scheduler_test.publish_result, ESP_OK);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_resume(service, "tick"));
    scheduler_test_advance_ms(MISSED_ADVANCE_MS);
    scheduler_test_settle();
    TEST_ASSERT_EQUAL(1, snapshot_of("tick").missed_count);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_stop(service, SCHEDULER_TEST_STOP_MS));

    // Run counts are checkpointed and survive a restart.
    scheduler_test_delete();
    scheduler_test_create();
    TEST_ASSERT_EQUAL(2, snapshot_of("tick").run_count);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_remove(g_scheduler_test.service, "tick"));
}
