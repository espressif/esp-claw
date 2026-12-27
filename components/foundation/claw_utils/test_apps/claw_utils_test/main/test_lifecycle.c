/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lifecycle.h"
#include "esp_timer.h"
#include "test_task_probe.h"
#include "unity.h"
#include <assert.h>
#include <stdatomic.h>
#include <unistd.h>

#define LIFECYCLE_WORKER_STACK_BYTES 8192
#define LIFECYCLE_IDLE_TIMEOUT_MS    2000

typedef struct {
    claw_lifecycle_handle_t owner;
    atomic_bool entered, hold;
    unsigned stage, calls;
    bool fail_middle;
} fixture_t;

static fixture_t s_fixture;

static esp_err_t drain(void *ctx, int64_t deadline)
{
    fixture_t *fixture = ctx;
    ++fixture->calls;
    atomic_store(&fixture->entered, true);
    assert(!claw_lifecycle_acquire(fixture->owner));
    assert(claw_lifecycle_stop(fixture->owner, 1) == ESP_ERR_INVALID_STATE);
    uint32_t before = claw_lifecycle_remaining_ms(deadline);
    while (atomic_load(&fixture->hold)) {
        usleep(1000);
    }
    // A native operation may block longer than its caller's wait. Owner and
    // phase state must remain valid until that single worker completes.
    assert(claw_lifecycle_remaining_ms(deadline) <= before);
    if (!fixture->stage) {
        fixture->stage = 1;
    }
    if (fixture->fail_middle) {
        fixture->fail_middle = false;
        return ESP_FAIL;
    }
    fixture->stage = 3;
    return ESP_OK;
}

static fixture_t *new_owner(void)
{
    fixture_t *f = &s_fixture;
    f->stage = f->calls = 0;
    atomic_store(&f->entered, false);
    atomic_store(&f->hold, false);
    f->fail_middle = false;
    TEST_ASSERT(claw_lifecycle_create(&(claw_lifecycle_config_t) {
        .drain = drain, .ctx = f
    }, &f->owner) == ESP_OK);
    return f;
}

static void wait_idle(void)
{
    TEST_ASSERT(test_task_wait_idle(LIFECYCLE_IDLE_TIMEOUT_MS));
}

TEST_CASE("stop during initialization blocks publication and waits for the startup owner", "[lifecycle]")
{
    fixture_t *f = new_owner();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_start_acquire(f->owner));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lifecycle_start_acquire(f->owner));
    TEST_ASSERT_FALSE(claw_lifecycle_acquire(f->owner));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_lifecycle_stop(f->owner, 10));
    wait_idle();
    TEST_ASSERT_FALSE(atomic_load(&f->entered));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lifecycle_open(f->owner));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lifecycle_delete(f->owner));
    claw_lifecycle_release(f->owner);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_stop(f->owner, LIFECYCLE_IDLE_TIMEOUT_MS));
    wait_idle();
    TEST_ASSERT_EQUAL(1, f->calls);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, claw_lifecycle_start_acquire(f->owner));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_delete(f->owner));
}

TEST_CASE("startup lease protects readiness publication even after admission opens", "[lifecycle]")
{
    fixture_t *f = new_owner();
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_start_acquire(f->owner));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_open(f->owner));
    TEST_ASSERT_TRUE(claw_lifecycle_acquire(f->owner));
    claw_lifecycle_release(f->owner);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_lifecycle_stop(f->owner, 10));
    wait_idle();
    TEST_ASSERT_FALSE(atomic_load(&f->entered));
    claw_lifecycle_release(f->owner);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_stop(f->owner, LIFECYCLE_IDLE_TIMEOUT_MS));
    wait_idle();
    TEST_ASSERT_EQUAL(1, f->calls);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_delete(f->owner));
}

TEST_CASE("lifecycle leases hold off shutdown until released", "[lifecycle]")
{
    fixture_t *f = new_owner();
    TEST_ASSERT(!claw_lifecycle_acquire(f->owner));
    TEST_ASSERT(claw_lifecycle_open(f->owner) == ESP_OK);
    TEST_ASSERT(claw_lifecycle_acquire(f->owner));
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 10) == ESP_ERR_TIMEOUT);
    wait_idle();
    TEST_ASSERT(!f->calls && !claw_lifecycle_acquire(f->owner));
    claw_lifecycle_release(f->owner);
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 1000) == ESP_OK);
    wait_idle();
    TEST_ASSERT_EQUAL_UINT32(LIFECYCLE_WORKER_STACK_BYTES, test_task_last_stack_size());
    TEST_ASSERT(f->stage == 3 && f->calls == 1);
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 0) == ESP_OK && claw_lifecycle_open(f->owner) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_OK);
}

TEST_CASE("lifecycle retains the owner after a failed drain for a retry", "[lifecycle]")
{
    fixture_t *f = new_owner();
    f->fail_middle = true;
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 1000) == ESP_FAIL);
    wait_idle();
    TEST_ASSERT(f->stage == 1);
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 1000) == ESP_OK);
    wait_idle();
    TEST_ASSERT(f->calls == 2 && f->stage == 3);
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_OK);
}

TEST_CASE("lifecycle reports a worker start failure and allows a retry", "[lifecycle]")
{
    fixture_t *f = new_owner();
    test_task_fail_next();
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 10) == ESP_ERR_NO_MEM && !f->calls);
    TEST_ASSERT(!claw_lifecycle_acquire(f->owner));
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 1000) == ESP_OK);
    wait_idle();
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_OK);
}

TEST_CASE("lifecycle bounds the caller wait while one worker stays blocked", "[lifecycle]")
{
    fixture_t *f = new_owner();
    atomic_store(&f->hold, true);
    int64_t start = esp_timer_get_time();
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 10) == ESP_ERR_TIMEOUT);
    TEST_ASSERT(esp_timer_get_time() - start < 250000);
    TEST_ASSERT(atomic_load(&f->entered) && f->calls == 1);
    unsigned count = test_task_created();
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 0) == ESP_ERR_TIMEOUT && test_task_created() == count);
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_ERR_INVALID_STATE);
    atomic_store(&f->hold, false);
    wait_idle();
    TEST_ASSERT(claw_lifecycle_stop(f->owner, 0) == ESP_OK && f->calls == 1);
    TEST_ASSERT(claw_lifecycle_delete(f->owner) == ESP_OK);
}

TEST_CASE("lifecycle extends the worker deadline across overlapping stop calls", "[lifecycle]")
{
    fixture_t *f = new_owner();
    atomic_store(&f->hold, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_open(f->owner));
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_lifecycle_stop(f->owner, 20));
    TEST_ASSERT_TRUE(atomic_load(&f->entered));
    unsigned created = test_task_created();
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, claw_lifecycle_stop(f->owner, 40));
    TEST_ASSERT_EQUAL(created, test_task_created());
    atomic_store(&f->hold, false);
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_stop(f->owner, 500));
    wait_idle();
    TEST_ASSERT_EQUAL(1, f->calls);
    TEST_ASSERT_EQUAL(created, test_task_created());
    TEST_ASSERT_EQUAL(ESP_OK, claw_lifecycle_delete(f->owner));
}
