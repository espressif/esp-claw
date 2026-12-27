/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "claw_scheduler_internal.h"
#include "scheduler_test.h"
#include "unity.h"

static claw_scheduler_snapshot_t snapshot_of(const char *id)
{
    claw_scheduler_snapshot_t snapshot;
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, claw_scheduler_get_snapshot(g_scheduler_test.service, id, &snapshot), id);
    return snapshot;
}

static void add(const char *json)
{
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    TEST_ASSERT_NOT_NULL(item);
    scheduler_test_parse(json, item);
    esp_err_t err = claw_scheduler_add(g_scheduler_test.service, item);
    free(item);
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

TEST_CASE("malformed reloads and failed writes keep the current definitions", "[scheduler]")
{
    scheduler_test_create();
    add("{\"id\":\"kept\",\"kind\":\"interval\",\"interval_ms\":60000}");
    scheduler_test_put_file(g_scheduler_test.path, "[{\"id\":\"bad\",\"kind\":\"unknown\"}]");
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_scheduler_reload(g_scheduler_test.service));
    snapshot_of("kept");
    // A definition write that cannot be committed rolls RAM back.
    scheduler_test_fail_rename(true);
    TEST_ASSERT_NOT_EQUAL(ESP_OK, claw_scheduler_remove(g_scheduler_test.service, "kept"));
    scheduler_test_fail_rename(false);
    snapshot_of("kept");
}

TEST_CASE("startup recovers the backup, discards corrupt state and sets broken files aside", "[scheduler]")
{
    scheduler_test_put_file(g_scheduler_test.backup, "[{\"id\":\"recovered\",\"kind\":\"interval\",\"interval_ms\":1000}]");
    scheduler_test_create();
    TEST_ASSERT_EQUAL(0, access(g_scheduler_test.path, F_OK));
    TEST_ASSERT_NOT_EQUAL(0, access(g_scheduler_test.backup, F_OK));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_trigger_now(g_scheduler_test.service, "recovered"));
    TEST_ASSERT_EQUAL(1, snapshot_of("recovered").run_count);
    scheduler_test_delete();

    claw_scheduler_entry_t probe = {0};
    scheduler_test_corrupt_state();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_scheduler_load_state(g_scheduler_test.path, &probe, 1));
    scheduler_test_create();
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_scheduler_load_state(g_scheduler_test.path, &probe, 1));
    TEST_ASSERT_EQUAL(0, snapshot_of("recovered").run_count);
    scheduler_test_delete();

    scheduler_test_put_file(g_scheduler_test.path, "[broken");
    scheduler_test_create();
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_list_json(g_scheduler_test.service, &json));
    TEST_ASSERT_EQUAL_STRING("[]", json);
    free(json);
    TEST_ASSERT_NOT_EQUAL(0, access(g_scheduler_test.path, F_OK));
    TEST_ASSERT_EQUAL(0, access(g_scheduler_test.corrupt, F_OK));
}

TEST_CASE("awaited completions stay uncertain across a restart", "[scheduler]")
{
    g_scheduler_test.config.await_completion = true;
    scheduler_test_create();
    add("{\"id\":\"receipt\",\"kind\":\"once\",\"start_at_ms\":\"1893456000001\"}");
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_trigger_now(g_scheduler_test.service, "receipt"));
    claw_scheduler_snapshot_t snapshot = snapshot_of("receipt");
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_RUNNING, snapshot.status);
    TEST_ASSERT_EQUAL(0, snapshot.run_count);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_scheduler_remove(g_scheduler_test.service, "receipt"));

    // A checkpointed accepted operation must become neither scheduled work nor a false success after restart.
    scheduler_test_delete();
    scheduler_test_create();
    snapshot = snapshot_of("receipt");
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_ERROR, snapshot.status);
    TEST_ASSERT_EQUAL(0, snapshot.run_count);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_scheduler_complete_event(g_scheduler_test.service, g_scheduler_test.pending_id, ESP_OK));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_trigger_now(g_scheduler_test.service, "receipt"));
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_complete_event(g_scheduler_test.service, g_scheduler_test.pending_id, ESP_FAIL));
    snapshot = snapshot_of("receipt");
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_ERROR, snapshot.status);
    TEST_ASSERT_EQUAL(0, snapshot.run_count);
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_scheduler_complete_event(g_scheduler_test.service, g_scheduler_test.pending_id, ESP_OK));
    atomic_store(&g_scheduler_test.complete_inline, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_trigger_now(g_scheduler_test.service, "receipt"));
    snapshot = snapshot_of("receipt");
    TEST_ASSERT_EQUAL(CLAW_SCHEDULER_STATUS_COMPLETED, snapshot.status);
    TEST_ASSERT_EQUAL(1, snapshot.run_count);
}
