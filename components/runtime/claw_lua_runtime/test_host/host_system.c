/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include "esp_system.h"
#include "esp_timer.h"
#include "claw_time_sync.h"
struct host_timer_t {
    esp_timer_create_args_t config;
    bool active;
    struct host_timer_t *next;
};
static esp_timer_handle_t timers;
static atomic_uint restarts;
time_t time(time_t *out)
{
    time_t now = 1794538123;
    if (out) {
        *out = now;
    } return now;
}

const char *claw_get_version(void)
{
    return "host version";
}

const char *claw_get_git_version(void)
{
    return "host revision";
}

bool claw_time_sync_is_valid(void)
{
    return true;
}

esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle)
{
    (void)handle;
    return ESP_ERR_INVALID_STATE;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *config, esp_timer_handle_t *out)
{
    *out = calloc(1, sizeof(**out)); assert(*out); (*out)->config = *config; (*out)->next = timers; timers = *out; return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t delay)
{
    assert(delay >= 100000);
    if (timer->active) {
        return ESP_ERR_INVALID_STATE;
    } timer->active = true;
    return ESP_OK;
}

bool esp_timer_is_active(esp_timer_handle_t timer)
{
    return timer->active;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    timer->active = false;
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    esp_timer_handle_t *cursor = &timers;
    while (*cursor != timer) {
        cursor = &(*cursor)->next;
    }*cursor = timer->next;
    free(timer);
    return ESP_OK;
}

void esp_restart(void)
{
    atomic_fetch_add(&restarts, 1);
}

void host_system_fire_timers(void)
{
    for (esp_timer_handle_t t = timers; t; t = t->next) {
        if (t->active) {
            t->active = false;
            t->config.callback(t->config.arg);
        }
    }
}

unsigned host_system_pending_restarts(void)
{
    unsigned count = 0;
    for (esp_timer_handle_t t = timers; t; t = t->next) {
        count += t->active;
    } return count;
}

unsigned host_system_restart_count(void)
{
    return atomic_load(&restarts);
}
