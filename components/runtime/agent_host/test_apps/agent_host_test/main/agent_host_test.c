/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "agent_host_test.h"

#include "claw_agent_double.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

#define RESPOND_RETRIES 100

const claw_execution_context_t agent_host_test_console = {.source = CLAW_EXECUTION_CONSOLE, .principal = "test"};

void claw_test_case_setup(void)
{
    claw_agent_double_reset();
}

void claw_test_case_teardown(void)
{
    unsigned allocated = atomic_load(&claw_agent_double.allocated);
    unsigned frees = atomic_load(&claw_agent_double.frees);
    claw_agent_double_reset();
    TEST_ASSERT_EQUAL_MESSAGE(allocated, frees, "agent_host leaked or never received queued events");
}

void agent_host_test_sleep_ms(uint32_t ms)
{
    TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks ? ticks : 1);
}

void agent_host_test_wait_counter(atomic_uint *counter, unsigned expected)
{
    AGENT_HOST_TEST_POLL(atomic_load(counter) >= expected);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(expected, atomic_load(counter));
}

uint32_t agent_host_test_new_session(agent_host_handle_t handle, const claw_execution_context_t *ctx)
{
    uint32_t id;
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_create(handle, ctx, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, &id));
    TEST_ASSERT_EQUAL(ESP_OK, agent_host_session_open(handle, ctx, id));
    return id;
}

esp_err_t agent_host_test_respond(agent_host_handle_t handle, const claw_execution_context_t *ctx, uint32_t id,
                                  uint32_t request, const char *text)
{
    esp_err_t err = ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; i < RESPOND_RETRIES && err == ESP_ERR_INVALID_STATE; ++i) {
        err = agent_host_session_respond(handle, ctx, id, request, text);
        if (err == ESP_ERR_INVALID_STATE) {
            agent_host_test_sleep_ms(1);
        }
    }
    return err;
}
