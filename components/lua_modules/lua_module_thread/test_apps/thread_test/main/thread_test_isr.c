/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "thread_test_isr.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include "claw_lua_ipc.h"
#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define ALARM_PERIOD_US 50000
#define START_TIMEOUT_US 3000000
#define JOB_TIMEOUT_MS 15000

typedef struct {
    claw_lua_ipc_handle_t endpoint;
    atomic_uint alarms, in_isr;
} timer_observer_t;

static bool IRAM_ATTR on_alarm(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *ctx)
{
    (void)timer;
    (void)event;
    timer_observer_t *observer = ctx;
    if (atomic_load(&observer->alarms) == THREAD_TEST_ISR_SAMPLES) {
        return false;
    }
    atomic_fetch_add(&observer->alarms, 1);
    if (xPortInIsrContext()) {
        atomic_fetch_add(&observer->in_isr, 1);
    }
    return claw_lua_ipc_signal_from_isr(observer->endpoint);
}

static esp_err_t wait_for_reader(claw_lua_ipc_handle_t endpoint)
{
    int64_t deadline = esp_timer_get_time() + START_TIMEOUT_US;
    do {
        bool terminal = false;
        if (claw_lua_ipc_observed(endpoint, 0, &terminal)) {
            return ESP_OK;
        }
        if (terminal) {
            return ESP_FAIL;
        }
        vTaskDelay(1);
    } while (esp_timer_get_time() < deadline);
    return ESP_ERR_TIMEOUT;
}

static esp_err_t release_timer(gptimer_handle_t timer, bool enabled, bool running)
{
    esp_err_t err = running ? gptimer_stop(timer) : ESP_OK;
    if (err == ESP_OK && enabled) {
        err = gptimer_disable(timer);
    }
    if (err == ESP_OK && timer) {
        err = gptimer_del_timer(timer);
    }
    return err;
}

esp_err_t thread_test_isr(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *host,
                          thread_test_isr_result_t *result)
{
    static const char reader[] =
        "local ipc=require('thread').ipc; assert(ipc.report_progress(0)); "
        "for i=1,args.count do assert(ipc.wait({'driver'},1500).driver,'missing timer alarm') end; "
        "assert(ipc.report_progress(args.count)); return args.count";
    *result = (thread_test_isr_result_t) {
        0
    };
    timer_observer_t *observer = heap_caps_calloc(1, sizeof(*observer), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!observer) {
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&observer->alarms, 0);
    atomic_init(&observer->in_isr, 0);
    char args[32];
    snprintf(args, sizeof(args), "{\"count\":%u}", (unsigned)THREAD_TEST_ISR_SAMPLES);
    const claw_lua_request_t request = {.code = reader, .args_json = args, .timeout_set = true, .timeout_ms = JOB_TIMEOUT_MS};
    claw_lua_job_id_t id;
    esp_err_t err = claw_lua_ipc_submit(runtime, &request, host, NULL, id, &observer->endpoint);
    bool submitted = err == ESP_OK;
    if (submitted) {
        err = wait_for_reader(observer->endpoint);
    }

    gptimer_handle_t timer = NULL;
    const gptimer_config_t config = {.clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000};
    const gptimer_event_callbacks_t callbacks = {.on_alarm = on_alarm};
    const gptimer_alarm_config_t alarm = {.alarm_count = ALARM_PERIOD_US, .flags.auto_reload_on_alarm = true};
    if (err == ESP_OK) {
        err = gptimer_new_timer(&config, &timer);
    }
    if (err == ESP_OK) {
        err = gptimer_register_event_callbacks(timer, &callbacks, observer);
    }
    if (err == ESP_OK) {
        err = gptimer_set_alarm_action(timer, &alarm);
    }
    bool enabled = false, running = false;
    if (err == ESP_OK) {
        err = gptimer_enable(timer);
        enabled = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = gptimer_start(timer);
        running = err == ESP_OK;
    }
    if (submitted) {
        if (err != ESP_OK) {
            claw_lua_runtime_cancel(runtime, CLAW_LUA_JOB_BY_ID, id, host, NULL);
        }
        claw_lua_job_snapshot_t snapshot = {0};
        esp_err_t wait = claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, host, JOB_TIMEOUT_MS, &snapshot);
        if (err == ESP_OK) {
            err = wait == ESP_OK && snapshot.status == CLAW_LUA_JOB_DONE ? ESP_OK : ESP_FAIL;
        }
        claw_lua_runtime_snapshot_free(&snapshot);
    }
    // Quiesce the producer before releasing its endpoint and user data.
    esp_err_t cleanup = release_timer(timer, enabled, running);
    if (cleanup != ESP_OK) {
        return cleanup;    // A live interrupt still owns this context.
    }
    result->alarms = atomic_load(&observer->alarms);
    result->in_isr = atomic_load(&observer->in_isr);
    if (err == ESP_OK) {
        uint64_t sequence;
        char *json = NULL;
        err = claw_lua_ipc_read_progress(observer->endpoint, &sequence, &json);
        if (err == ESP_OK) {
            result->lua_wakeups = (unsigned)strtoul(json, NULL, 10);
        }
        free(json);
    }
    claw_lua_ipc_release(observer->endpoint);
    free(observer);
    return err;
}
