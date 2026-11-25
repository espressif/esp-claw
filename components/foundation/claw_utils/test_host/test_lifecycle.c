/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lifecycle.h"
#include "claw_task.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
static atomic_bool fail_task;
static atomic_uint active_workers;
static pthread_t threads[16];
static unsigned created, joined;
typedef struct {
    TaskFunction_t fn;
    void *arg;
} invocation_t;
static void *run_worker(void *data)
{
    invocation_t call = *(invocation_t *)data;
    free(data);
    atomic_fetch_add(&active_workers, 1);
    call.fn(call.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *cfg, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    (void)out;
    assert(cfg->stack_size == 8192);
    if (atomic_exchange(&fail_task, false)) {
        return 0;
    }
    invocation_t *call = malloc(sizeof(*call));
    assert(call);
    *call = (invocation_t) {
        fn, arg
    };
    assert(created < 16);
    assert(pthread_create(&threads[created++], NULL, run_worker, call) == 0);
    return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    assert(!task);
    atomic_fetch_sub(&active_workers, 1);
    pthread_exit(NULL);
}

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void join_all(void)
{
    while (joined < created) {
        assert(pthread_join(threads[joined], NULL) == 0);
        ++joined;
    }
    assert(!atomic_load(&active_workers));
}

typedef struct {
    claw_lifecycle_handle_t owner;
    atomic_bool entered, hold;
    unsigned stage, calls;
    bool fail_middle;
} fixture_t;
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

static void new_owner(fixture_t *f)
{
    f->stage = f->calls = 0;
    atomic_store(&f->entered, false);
    atomic_store(&f->hold, false);
    f->fail_middle = false;
    assert(claw_lifecycle_create(&(claw_lifecycle_config_t) {
        .drain = drain, .ctx = f
    }, &f->owner) == ESP_OK);
}

int main(void)
{
    fixture_t *f = calloc(1, sizeof(*f));
    assert(f);
    new_owner(f);
    assert(!claw_lifecycle_acquire(f->owner));
    assert(claw_lifecycle_open(f->owner) == ESP_OK);
    assert(claw_lifecycle_acquire(f->owner));
    assert(claw_lifecycle_delete(f->owner) == ESP_ERR_INVALID_STATE);
    assert(claw_lifecycle_stop(f->owner, 10) == ESP_ERR_TIMEOUT);
    join_all();
    assert(!f->calls && !claw_lifecycle_acquire(f->owner));
    claw_lifecycle_release(f->owner);
    assert(claw_lifecycle_stop(f->owner, 1000) == ESP_OK);
    join_all();
    assert(f->stage == 3 && f->calls == 1);
    assert(claw_lifecycle_stop(f->owner, 0) == ESP_OK && claw_lifecycle_open(f->owner) == ESP_ERR_INVALID_STATE);
    assert(claw_lifecycle_delete(f->owner) == ESP_OK);
    new_owner(f);
    f->fail_middle = true;
    assert(claw_lifecycle_stop(f->owner, 1000) == ESP_FAIL);
    join_all();
    assert(f->stage == 1);
    assert(claw_lifecycle_delete(f->owner) == ESP_ERR_INVALID_STATE);
    assert(claw_lifecycle_stop(f->owner, 1000) == ESP_OK);
    join_all();
    assert(f->calls == 2 && f->stage == 3);
    assert(claw_lifecycle_delete(f->owner) == ESP_OK);
    new_owner(f);
    atomic_store(&fail_task, true);
    assert(claw_lifecycle_stop(f->owner, 10) == ESP_ERR_NO_MEM && !f->calls);
    assert(!claw_lifecycle_acquire(f->owner));
    assert(claw_lifecycle_stop(f->owner, 1000) == ESP_OK);
    join_all();
    assert(claw_lifecycle_delete(f->owner) == ESP_OK);
    new_owner(f);
    atomic_store(&f->hold, true);
    int64_t start = esp_timer_get_time();
    assert(claw_lifecycle_stop(f->owner, 10) == ESP_ERR_TIMEOUT);
    assert(esp_timer_get_time() - start < 250000);
    assert(atomic_load(&f->entered) && f->calls == 1);
    unsigned count = created;
    assert(claw_lifecycle_stop(f->owner, 0) == ESP_ERR_TIMEOUT && created == count);
    assert(claw_lifecycle_delete(f->owner) == ESP_ERR_INVALID_STATE);
    atomic_store(&f->hold, false);
    join_all();
    assert(claw_lifecycle_stop(f->owner, 0) == ESP_OK && f->calls == 1);
    assert(claw_lifecycle_delete(f->owner) == ESP_OK);
    free(f);
    puts("PASS: shutdown admission, leased requests, one retained worker, bounded caller wait, cleanup retry and "
         "task-start failure");
}
