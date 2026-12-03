/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_TEST_CODEC_SAMPLE_RATE 48000
#define AUDIO_TEST_CODEC_CHANNELS    2
#define AUDIO_TEST_CODEC_BITS        16

/**
 * @brief Create the mock output and input codec devices that the board-manager lookup returns
 *
 * Output writes are counted and dropped; input reads return a byte ramp. Both block for the real-time duration of the data.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE when already created, ESP_ERR_NO_MEM on allocation failure
 */
esp_err_t audio_test_codec_create(void);

/**
 * @brief Delete the mock codec devices; does nothing when they were not created
 */
void audio_test_codec_destroy(void);

/**
 * @brief Get the bytes the audio hubs have written to the mock output codec
 */
uint32_t audio_test_codec_output_bytes(void);

/**
 * @brief Get the bytes the audio hubs have read from the mock input codec
 */
uint32_t audio_test_codec_input_bytes(void);

#ifdef __cplusplus
}
#endif
