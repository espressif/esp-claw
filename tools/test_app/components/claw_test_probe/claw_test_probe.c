/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_probe.h"

#include "driver/pulse_cnt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "unity.h"

#define TEST_PROBE_POLL_MS 10
#define TEST_PROBE_MS_PER_S 1000

typedef struct {
    pcnt_unit_handle_t unit;
    pcnt_channel_handle_t channel;
} test_probe_t;

// Owned by the Unity task: started by a case, stopped in teardown.
static test_probe_t s_probe;

void claw_test_probe_start(int gpio)
{
    TEST_ASSERT_NULL(s_probe.unit);
    const pcnt_unit_config_t unit_config = {.low_limit = -1, .high_limit = INT16_MAX};
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_new_unit(&unit_config, &s_probe.unit));
    const pcnt_chan_config_t channel_config = {.edge_gpio_num = gpio, .level_gpio_num = -1};
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_new_channel(s_probe.unit, &channel_config, &s_probe.channel));
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_channel_set_edge_action(s_probe.channel, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD));
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_unit_enable(s_probe.unit));
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_unit_start(s_probe.unit));
}

void claw_test_probe_stop(void)
{
    if (s_probe.unit) {
        pcnt_unit_stop(s_probe.unit);
        pcnt_unit_disable(s_probe.unit);
    }
    if (s_probe.channel) {
        pcnt_del_channel(s_probe.channel);
        s_probe.channel = NULL;
    }
    if (s_probe.unit) {
        pcnt_del_unit(s_probe.unit);
        s_probe.unit = NULL;
    }
}

int claw_test_probe_count(void)
{
    int count = 0;
    TEST_ASSERT_NOT_NULL(s_probe.unit);
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_unit_get_count(s_probe.unit, &count));
    return count;
}

void claw_test_probe_wait_signal(uint32_t timeout_ms)
{
    for (uint32_t waited = 0; waited < timeout_ms && claw_test_probe_count() == 0; waited += TEST_PROBE_POLL_MS) {
        vTaskDelay(pdMS_TO_TICKS(TEST_PROBE_POLL_MS));
    }
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, claw_test_probe_count(), "no edges on the probed pin");
}

uint32_t claw_test_probe_measure_hz(uint32_t window_ms)
{
    TEST_ASSERT_NOT_EQUAL(0, window_ms);
    TEST_ASSERT_EQUAL(ESP_OK, pcnt_unit_clear_count(s_probe.unit));
    vTaskDelay(pdMS_TO_TICKS(window_ms));
    return (uint32_t)claw_test_probe_count() * TEST_PROBE_MS_PER_S / window_ms;
}
