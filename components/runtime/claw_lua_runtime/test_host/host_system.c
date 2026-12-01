/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <time.h>
#include "claw_time_sync.h"
time_t time(time_t *out)
{
    time_t now = 1794538123;
    if (out) {
        *out = now;
    }
    return now;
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

static uint32_t s_sync_attempts;
static time_t s_last_sync;

esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle, uint32_t *ret_attempt)
{
    (void)handle;
    // Completes the attempt at once so a waiting caller observes a finished synchronization.
    *ret_attempt = ++s_sync_attempts;
    s_last_sync = time(NULL);
    return ESP_OK;
}

esp_err_t claw_time_sync_get_status(claw_time_sync_handle_t handle, claw_time_sync_status_t *out)
{
    (void)handle;
    *out = (claw_time_sync_status_t) {
        .state = CLAW_TIME_SYNC_STATE_IDLE, .attempts = s_sync_attempts, .last_success_attempt = s_sync_attempts, .last_sync = s_last_sync,
    };
    return ESP_OK;
}
