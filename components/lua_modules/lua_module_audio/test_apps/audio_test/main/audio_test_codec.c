/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "audio_test_codec.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>
#include <sys/cdefs.h>

#include "audio_codec_data_if.h"
#include "audio_codec_if.h"
#include "dev_audio_codec.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define AUDIO_TEST_CODEC_MS_PER_S    1000
#define AUDIO_TEST_CODEC_BITS_PER_B  8
#define AUDIO_TEST_CODEC_OUTPUT_NAME "audio_dac"
#define AUDIO_TEST_CODEC_INPUT_NAME  "audio_adc"

static const char *TAG = "audio_test_codec";

typedef struct {
    audio_codec_if_t codec;
    audio_codec_data_if_t data;
    bool codec_opened;
    bool data_opened;
    uint32_t bytes_per_second;
    _Atomic uint32_t io_bytes;
    dev_audio_codec_handles_t handles;
} audio_test_codec_t;

// The board-manager lookup has no context argument, so the mock devices are file-scoped and owned by the Unity task.
static audio_test_codec_t s_output;
static audio_test_codec_t s_input;

static audio_test_codec_t *from_data(const audio_codec_data_if_t *h)
{
    return __containerof(h, audio_test_codec_t, data);
}

static audio_test_codec_t *from_hw(const audio_hw_base_t *h)
{
    return __containerof(h, audio_test_codec_t, codec.hw_base);
}

static int data_open(const audio_codec_data_if_t *h, void *cfg, int cfg_size)
{
    (void)cfg;
    (void)cfg_size;
    from_data(h)->data_opened = true;
    return ESP_CODEC_DEV_OK;
}

static bool data_is_open(const audio_codec_data_if_t *h)
{
    return from_data(h)->data_opened;
}

static int data_enable(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_type, bool enable)
{
    (void)h;
    (void)dev_type;
    (void)enable;
    return ESP_CODEC_DEV_OK;
}

static int data_set_fmt(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_type, esp_codec_dev_sample_info_t *fs)
{
    (void)dev_type;
    from_data(h)->bytes_per_second = fs->sample_rate * fs->channel * fs->bits_per_sample / AUDIO_TEST_CODEC_BITS_PER_B;
    return ESP_CODEC_DEV_OK;
}

// Block for as long as the hardware would take to move these bytes, so the hubs run in real time.
static void pace(const audio_test_codec_t *mock, int size)
{
    uint32_t ms = mock->bytes_per_second ? (uint32_t)((uint64_t)size * AUDIO_TEST_CODEC_MS_PER_S / mock->bytes_per_second) : 0;
    vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
}

static int data_read(const audio_codec_data_if_t *h, uint8_t *buf, int size)
{
    if (!h || !buf || size < 0) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    esp_err_t error = audio_test_codec_filter_input();
    if (error != ESP_OK) {
        return error;
    }
    audio_test_codec_t *mock = from_data(h);
    pace(mock, size);
    uint32_t offset = atomic_fetch_add(&mock->io_bytes, (uint32_t)size);
    for (int i = 0; i < size; i++) {
        buf[i] = (uint8_t)(offset + (uint32_t)i);
    }
    return ESP_CODEC_DEV_OK;
}

static int data_write(const audio_codec_data_if_t *h, uint8_t *buf, int size)
{
    if (!h || !buf || size < 0) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    esp_err_t err = audio_test_codec_filter_output(buf, (size_t)size);
    if (err != ESP_OK) {
        return err;
    }
    audio_test_codec_t *mock = from_data(h);
    pace(mock, size);
    atomic_fetch_add(&mock->io_bytes, (uint32_t)size);
    return ESP_CODEC_DEV_OK;
}

static int data_close(const audio_codec_data_if_t *h)
{
    from_data(h)->data_opened = false;
    return ESP_CODEC_DEV_OK;
}

static int codec_open(const audio_hw_base_t *h, void *cfg, int cfg_size)
{
    (void)cfg;
    (void)cfg_size;
    from_hw(h)->codec_opened = true;
    return ESP_CODEC_DEV_OK;
}

static bool codec_is_open(const audio_hw_base_t *h)
{
    return from_hw(h)->codec_opened;
}

static int codec_set_fs(const audio_hw_base_t *h, esp_codec_dev_sample_info_t *fs, esp_codec_dev_type_t type)
{
    (void)h;
    (void)fs;
    (void)type;
    return ESP_CODEC_DEV_OK;
}

static int codec_get_reg(const audio_hw_base_t *h, int reg, int *value)
{
    (void)h;
    (void)reg;
    (void)value;
    return ESP_CODEC_DEV_NOT_SUPPORT;
}

static int codec_close(const audio_hw_base_t *h)
{
    from_hw(h)->codec_opened = false;
    return ESP_CODEC_DEV_OK;
}

static int codec_enable(const audio_codec_if_t *h, bool enable)
{
    (void)h;
    (void)enable;
    return ESP_CODEC_DEV_OK;
}

static int codec_mute(const audio_codec_if_t *h, int ch_mask, bool mute)
{
    (void)h;
    (void)ch_mask;
    (void)mute;
    return ESP_CODEC_DEV_OK;
}

static int codec_set_vol(const audio_codec_if_t *h, int ch_mask, float db)
{
    (void)h;
    (void)ch_mask;
    (void)db;
    return ESP_CODEC_DEV_OK;
}

static const audio_hw_adc_if_t s_adc_if = {.ops = {.enable = codec_enable, .mute = codec_mute, .set_vol = codec_set_vol}};
static const audio_hw_dac_if_t s_dac_if = {.ops = {.enable = codec_enable, .mute = codec_mute, .set_vol = codec_set_vol}};

static esp_err_t create_device(audio_test_codec_t *mock, esp_codec_dev_type_t type)
{
    memset(mock, 0, sizeof(*mock));
    mock->codec.hw_base = (audio_hw_base_t) {
        .open = codec_open, .is_open = codec_is_open, .set_fs = codec_set_fs, .get_reg = codec_get_reg, .close = codec_close,
    };
    mock->codec.adc_if = &s_adc_if;
    mock->codec.dac_if = &s_dac_if;
    mock->data = (audio_codec_data_if_t) {
        .open = data_open, .is_open = data_is_open, .enable = data_enable, .set_fmt = data_set_fmt, .read = data_read, .write = data_write,
        .close = data_close,
    };
    // Board-manager devices hand out already opened interfaces.
    mock->codec.hw_base.open(&mock->codec.hw_base, NULL, 0);
    mock->data.open(&mock->data, NULL, 0);
    esp_codec_dev_cfg_t cfg = {.dev_type = type, .codec_if = &mock->codec, .data_if = &mock->data};
    mock->handles.codec_dev = esp_codec_dev_new(&cfg);
    return mock->handles.codec_dev ? ESP_OK : ESP_ERR_NO_MEM;
}

static void delete_device(audio_test_codec_t *mock)
{
    if (mock->handles.codec_dev) {
        esp_codec_dev_delete(mock->handles.codec_dev);
        mock->handles.codec_dev = NULL;
    }
}

esp_err_t audio_test_codec_create(void)
{
    if (s_output.handles.codec_dev || s_input.handles.codec_dev) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = create_device(&s_output, ESP_CODEC_DEV_TYPE_OUT);
    if (err == ESP_OK) {
        err = create_device(&s_input, ESP_CODEC_DEV_TYPE_IN);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mock codec create failed: %s", esp_err_to_name(err));
        audio_test_codec_destroy();
    }
    return err;
}

void audio_test_codec_destroy(void)
{
    delete_device(&s_output);
    delete_device(&s_input);
}

uint32_t audio_test_codec_output_bytes(void)
{
    return atomic_load(&s_output.io_bytes);
}

uint32_t audio_test_codec_input_bytes(void)
{
    return atomic_load(&s_input.io_bytes);
}

esp_err_t __wrap_esp_board_manager_get_device_handle(const char *name, void **out)
{
    if (!name || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!strcmp(name, AUDIO_TEST_CODEC_OUTPUT_NAME) && s_output.handles.codec_dev) {
        *out = &s_output.handles;
    } else if (!strcmp(name, AUDIO_TEST_CODEC_INPUT_NAME) && s_input.handles.codec_dev) {
        *out = &s_input.handles;
    }
    return *out ? ESP_OK : ESP_ERR_NOT_FOUND;
}
