/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_TEST_CODEC_SAMPLE_RATE 48000
#define AUDIO_TEST_CODEC_CHANNELS    2
#define AUDIO_TEST_CODEC_BITS        16

/**
 * @brief Create the output and input codec fixture
 *
 * By default, paced mock codecs drop output and return an input byte ramp. AUDIO_TEST_BOARD_CODEC
 * instead initializes audio_dac/audio_adc from the selected board and counts successful hardware transfers.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE when already created, ESP_ERR_NO_MEM on allocation failure,
 *         or an error from Board Manager in hardware mode
 */
esp_err_t audio_test_codec_create(void);

/**
 * @brief Release the codec fixture after the hubs have stopped; safe when not created
 */
void audio_test_codec_destroy(void);

/**
 * @brief Apply the Unity fixture's one-shot output fault, normally a no-op
 *
 * @param[in] data   PCM buffer being written
 * @param[in] bytes  Buffer length in bytes
 *
 * @return
 *       - ESP_OK    Allow write
 *       - ESP_FAIL  Injected test fault
 */
esp_err_t audio_test_codec_filter_output(const void *data, size_t bytes);

/**
 * @brief Apply the Unity fixture's one-shot input fault, normally a no-op
 *
 * @return
 *       - ESP_OK    Allow read
 *       - ESP_FAIL  Injected test fault
 */
esp_err_t audio_test_codec_filter_input(void);

/**
 * @brief Get the bytes the audio hubs have written to the test output codec
 */
uint32_t audio_test_codec_output_bytes(void);

/**
 * @brief Get the bytes the audio hubs have read from the test input codec
 */
uint32_t audio_test_codec_input_bytes(void);

#ifdef __cplusplus
}
#endif
