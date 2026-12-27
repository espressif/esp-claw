/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>

#include "claw_scheduler_internal.h"
#include "scheduler_test.h"
#include "unity.h"

#define CRON_JSON_BYTES 128
// Saturday 2026-12-05 12:00 UTC.
#define CRON_ANCHOR_MS  INT64_C(1796472000000)

TEST_CASE("interval and cron definitions compute the next fire time", "[scheduler]")
{
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    TEST_ASSERT_NOT_NULL(item);
    int64_t next = 0;
    scheduler_test_parse("{\"id\":\"fast\",\"kind\":\"interval\",\"interval_ms\":1,\"start_at_ms\":\"1\"}", item);
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_compute_next_fire(item, SCHEDULER_TEST_EPOCH_MS, 0, &next));
    TEST_ASSERT_TRUE(next == SCHEDULER_TEST_EPOCH_MS + 1);
    static const struct {
        const char *expr;
        int64_t next_ms;
    } cron_cases[] = {
        {"30 8 * * 1-5", INT64_C(1796632200000)},          // Monday 08:30
        {"0,30 9-17/4 * * *", INT64_C(1796475600000)},     // Same day 13:00
        {"5-59/20 * * * *", INT64_C(1796472300000)},       // Same day 12:05
        {"0 0 * * 7", INT64_C(1796515200000)},             // Sunday alias
        {"0 0 1,15 * 5", INT64_C(1796947200000)},          // Friday 12-11 matches before the 15th
        {"0 0 1,15 * *", INT64_C(1797292800000)},          // 15th when weekday is unrestricted
        {"0 9 * jan,JUL Mon-Fri", INT64_C(1798794000000)}, // Friday 2027-01-01 09:00
        {"0 0 30 2 mon", INT64_C(1801440000000)},          // Feb 30 is unreachable, but February Mondays match
        {"@daily", INT64_C(1796515200000)},
        {" @HOURLY ", INT64_C(1796475600000)},
        {"0 0 29 2 *", INT64_C(1835395200000)},            // Next leap day is more than a year away
    };
    for (size_t i = 0; i < sizeof(cron_cases) / sizeof(cron_cases[0]); ++i) {
        char json[CRON_JSON_BYTES];
        snprintf(json, sizeof(json), "{\"id\":\"cron\",\"kind\":\"cron\",\"cron_expr\":\"%s\"}", cron_cases[i].expr);
        scheduler_test_parse(json, item);
        TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, claw_scheduler_compute_next_fire(item, CRON_ANCHOR_MS, 0, &next), cron_cases[i].expr);
        TEST_ASSERT_TRUE_MESSAGE(next == cron_cases[i].next_ms, cron_cases[i].expr);
    }
    free(item);
}

TEST_CASE("malformed definitions are rejected; unreachable ones load but cannot be added", "[scheduler]")
{
    static const char *const bad[] = {
        "{\"id\":\"bad\",\"id\":\"duplicate\",\"kind\":\"interval\",\"interval_ms\":1}",
        "{\"id\":\"bad\\u0000hidden\",\"kind\":\"interval\",\"interval_ms\":1}",
        "{\"id\":\"bad\",\"kind\":\"unknown\"}",
        "{\"id\":\"bad\",\"kind\":\"interval\",\"interval_ms\":1e99}",
        "{\"id\":\"bad\",\"kind\":\"interval\",\"interval_ms\":1.2}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"*/1x * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"999999999999999999999 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"5-1 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"1-2-3 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"1,,2 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"*/0 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"0 0 * * 8\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"0 0 * * monday\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"0 0 * * mon-sun\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"@reboot\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"@daily *\"}",
        "{\"id\":\"bad\",\"kind\":\"interval\",\"interval_ms\":1,\"payload_json\":\"{bad}\"}",
        "{\"id\":\"bad\",\"kind\":\"once\",\"start_at_ms\":\"9223372036854775807\"}",
        "{\"id\":\"bad\",\"kind\":\"once\",\"start_at_ms\":100,\"end_at_ms\":10}",
    };
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    TEST_ASSERT_NOT_NULL(item);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        TEST_ASSERT_NOT_EQUAL_MESSAGE(ESP_OK, claw_scheduler_parse_item_json_string(bad[i], item), bad[i]);
    }
    // Definitions saved by older firmware may name dates that never occur.
    scheduler_test_parse("{\"id\":\"never\",\"kind\":\"cron\",\"cron_expr\":\"0 0 31 4,6,9,11 *\"}", item);
    int64_t next = 0;
    TEST_ASSERT_EQUAL(ESP_FAIL, claw_scheduler_compute_next_fire(item, CRON_ANCHOR_MS, 0, &next));
    scheduler_test_create();
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_scheduler_add(g_scheduler_test.service, item));
    free(item);
}
