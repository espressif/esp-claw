/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mosaico_trial_service.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "claw_test_runner.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mosaico_trial.h"
#include "test_mocks.h"
#include "unity.h"

#define FAKE_TOKEN_SIZE 512
#define TEST_TIMEOUT_MS 3000

// The fake server can hold a refresh in flight across a settings change.
static atomic_uint s_requests;
static atomic_bool s_hold;

void claw_test_case_setup(void)
{
    mock_task_set_active(true);
}

void claw_test_case_teardown(void)
{
    atomic_store(&s_hold, false);
    mock_task_set_active(false);
}

esp_err_t mosaico_trial_fetch(mosaico_trial_credentials_t *out)
{
    atomic_fetch_add(&s_requests, 1);
    while (atomic_load(&s_hold)) {
        vTaskDelay(1);
    }
    char *key = malloc(FAKE_TOKEN_SIZE + 1);
    if (!key) {
        return ESP_ERR_NO_MEM;
    }
    memset(key, 'a', FAKE_TOKEN_SIZE);
    key[FAKE_TOKEN_SIZE] = 0;
    *out = (mosaico_trial_credentials_t) {
        .base_url = "https://example.invalid/v1", .token = key, .lifetime_s = 1
    };
    return ESP_OK;
}

typedef struct {
    atomic_uint publications;
    atomic_bool online;
} trial_test_t;

static bool online(void *ctx)
{
    return atomic_load(&((trial_test_t *)ctx)->online);
}

static esp_err_t publish(void *ctx, const llm_settings_t *settings, const claw_agent_api_config_t *api)
{
    if (settings->llm_api_key[0] || settings->llm_base_url[0] || strcmp(api->auth_type, "bearer") ||
            strcmp(api->base_url, "https://example.invalid/v1") || strlen(api->api_key) != FAKE_TOKEN_SIZE) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    atomic_fetch_add(&((trial_test_t *)ctx)->publications, 1);
    return ESP_OK;
}

static void wait_for_count(atomic_uint *count, unsigned expected)
{
    TickType_t started = xTaskGetTickCount();
    while (atomic_load(count) < expected && xTaskGetTickCount() - started < pdMS_TO_TICKS(TEST_TIMEOUT_MS)) {
        vTaskDelay(1);
    }
}

TEST_CASE("Trial rejects offline switches, refreshes short credentials and discards late responses", "[mosaico_trial]")
{
    trial_test_t state = {0};
    llm_settings_t llm = {0};
    llm_settings_select_trial(&llm);
    const claw_llm_trial_callbacks_t callbacks = {.ctx = &state, .online = online, .publish = publish};
    mosaico_trial_service_handle_t trial = NULL;
    atomic_store(&s_requests, 0);
    atomic_store(&s_hold, false);
    mock_fail_next_task();
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, mosaico_trial_service_create(&callbacks, &trial));
    TEST_ASSERT_NULL(trial);
    TEST_ASSERT_EQUAL(ESP_OK, mosaico_trial_service_create(&callbacks, &trial));
    esp_err_t offline = mosaico_trial_service_enable(trial, &llm, false);
    atomic_store(&state.online, true);
    esp_err_t activated = mosaico_trial_service_enable(trial, &llm, false);
    wait_for_count(&state.publications, 2);
    atomic_store(&s_hold, true);
    wait_for_count(&s_requests, 3);
    mosaico_trial_service_pause(trial);
    unsigned published = atomic_load(&state.publications);
    esp_err_t busy = mosaico_trial_service_delete(trial, 0);
    atomic_store(&s_hold, false);
    if (busy != ESP_OK) {
        TEST_ASSERT_EQUAL(ESP_OK, mosaico_trial_service_delete(trial, TEST_TIMEOUT_MS));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, offline);
    TEST_ASSERT_EQUAL(ESP_OK, activated);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(2, published);
    TEST_ASSERT_EQUAL(ESP_ERR_TIMEOUT, busy);
    TEST_ASSERT_EQUAL_UINT(published, atomic_load(&state.publications));
}
