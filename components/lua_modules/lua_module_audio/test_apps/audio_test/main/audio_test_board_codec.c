/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_test_codec.h"

#include <stdatomic.h>
#include <stdbool.h>

#include "dev_audio_codec.h"
#include "esp_board_manager.h"
#include "esp_codec_dev.h"
#include "esp_log.h"

#define AUDIO_TEST_OUTPUT_NAME "audio_dac"
#define AUDIO_TEST_INPUT_NAME  "audio_adc"

static const char *TAG = "audio_test_board";

/* Linker wrappers have no context; the Unity fixture owns this state. */
static struct {
    dev_audio_codec_handles_t *output;
    dev_audio_codec_handles_t *input;
    bool output_initialized;
    bool input_initialized;
    _Atomic uint32_t output_bytes;
    _Atomic uint32_t input_bytes;
} s_fixture;

int __real_esp_codec_dev_write(esp_codec_dev_handle_t codec, void *data, int len);
int __real_esp_codec_dev_read(esp_codec_dev_handle_t codec, void *data, int len);

int __wrap_esp_codec_dev_write(esp_codec_dev_handle_t codec, void *data, int len)
{
    if (len > 0 && s_fixture.output && codec == s_fixture.output->codec_dev) {
        esp_err_t err = audio_test_codec_filter_output(data, (size_t)len);
        if (err != ESP_OK) {
            return err;
        }
    }
    int ret = __real_esp_codec_dev_write(codec, data, len);
    if (ret == ESP_CODEC_DEV_OK && len > 0 && s_fixture.output && codec == s_fixture.output->codec_dev) {
        atomic_fetch_add(&s_fixture.output_bytes, (uint32_t)len);
    }
    return ret;
}

int __wrap_esp_codec_dev_read(esp_codec_dev_handle_t codec, void *data, int len)
{
    if (len > 0 && s_fixture.input && codec == s_fixture.input->codec_dev) {
        esp_err_t error = audio_test_codec_filter_input();
        if (error != ESP_OK) {
            return error;
        }
    }
    int ret = __real_esp_codec_dev_read(codec, data, len);
    if (ret == ESP_CODEC_DEV_OK && len > 0 && s_fixture.input && codec == s_fixture.input->codec_dev) {
        atomic_fetch_add(&s_fixture.input_bytes, (uint32_t)len);
    }
    return ret;
}

void audio_test_codec_destroy(void)
{
    /* The hubs must be stopped before releasing the borrowed codec handles. */
    if (s_fixture.input_initialized) {
        esp_err_t err = esp_board_manager_deinit_device_by_name(AUDIO_TEST_INPUT_NAME);
        if (err == ESP_OK) {
            s_fixture.input = NULL;
            s_fixture.input_initialized = false;
        } else {
            ESP_LOGE(TAG, "ADC cleanup failed: %s", esp_err_to_name(err));
        }
    }
    if (s_fixture.output_initialized) {
        esp_err_t err = esp_board_manager_deinit_device_by_name(AUDIO_TEST_OUTPUT_NAME);
        if (err == ESP_OK) {
            s_fixture.output = NULL;
            s_fixture.output_initialized = false;
        } else {
            ESP_LOGE(TAG, "DAC cleanup failed: %s", esp_err_to_name(err));
        }
    }
}

esp_err_t audio_test_codec_create(void)
{
    if (s_fixture.output_initialized || s_fixture.input_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_fixture.output_bytes, 0);
    atomic_store(&s_fixture.input_bytes, 0);
    esp_err_t err = esp_board_manager_init_device_by_name(AUDIO_TEST_OUTPUT_NAME);
    if (err != ESP_OK) {
        return err;
    }
    s_fixture.output_initialized = true;
    err = esp_board_manager_init_device_by_name(AUDIO_TEST_INPUT_NAME);
    if (err == ESP_OK) {
        s_fixture.input_initialized = true;
        err = esp_board_manager_get_device_handle(AUDIO_TEST_OUTPUT_NAME, (void **)&s_fixture.output);
    }
    if (err == ESP_OK) {
        err = esp_board_manager_get_device_handle(AUDIO_TEST_INPUT_NAME, (void **)&s_fixture.input);
    }
    if (err == ESP_OK && (!s_fixture.output || !s_fixture.output->codec_dev || !s_fixture.input || !s_fixture.input->codec_dev)) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Codec fixture initialization failed: %s", esp_err_to_name(err));
        audio_test_codec_destroy();
    }
    return err;
}

uint32_t audio_test_codec_output_bytes(void)
{
    return atomic_load(&s_fixture.output_bytes);
}

uint32_t audio_test_codec_input_bytes(void)
{
    return atomic_load(&s_fixture.input_bytes);
}
