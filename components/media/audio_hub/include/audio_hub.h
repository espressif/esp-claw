/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>

#include "audio_capture.h"
#include "audio_mixer.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Combined configuration for the shared audio mixer and capture hubs
 */
typedef struct {
    audio_mixer_config_t mixer;     /*!< Audio mixer configuration */
    audio_capture_config_t capture; /*!< Audio capture configuration */
} audio_hub_config_t;

/**
 * @brief Default configuration for audio_hub_start()
 */
#define AUDIO_HUB_DEFAULT_CONFIG()                                                                                     \
    {                                                                                                                  \
        .mixer = AUDIO_MIXER_DEFAULT_CONFIG(), .capture = AUDIO_CAPTURE_DEFAULT_CONFIG(),                              \
    }

/**
 * @brief Start the shared audio mixer and capture hubs
 *
 *        Idempotent when both hubs are already started. Rolls back the mixer if capture fails
 *        to start.
 *
 * @param[in] config  Service configuration (e.g. AUDIO_HUB_DEFAULT_CONFIG())
 *
 * @return
 *       - ESP_OK                 On success, or already started
 *       - ESP_ERR_INVALID_ARG    config is NULL
 *       - ESP_ERR_INVALID_STATE  Hub is in a partially started state
 *       - ESP_ERR_NOT_SUPPORTED  Board audio codec support is disabled
 *       - Others                 Error from audio_mixer_start() or audio_capture_start()
 */
esp_err_t audio_hub_start(const audio_hub_config_t *config);

/**
 * @brief Check whether both the shared mixer and capture hubs are running
 *
 * @return
 *       - true   Both mixer and capture hubs are started
 *       - false  Not started, partially started, or board audio codec support is disabled
 */
bool audio_hub_is_started(void);

/**
 * @brief Stop the shared audio capture and mixer hubs
 *
 *        Also cleans up partially started hubs.
 *
 * @note Quiesce and close all mixer tracks and capture subscribers before calling this function.
 *
 * @return
 *       - ESP_OK  On success, or nothing was running
 *       - Others  Error from audio_capture_stop() or audio_mixer_stop()
 */
esp_err_t audio_hub_stop(void);

/**
 * @brief Get the shared audio mixer handle
 *
 * @param[out] out_mixer  Shared mixer handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    out_mixer is NULL
 *       - ESP_ERR_INVALID_STATE  Mixer is not started
 *       - ESP_ERR_NOT_SUPPORTED  Board audio codec support is disabled
 */
esp_err_t audio_hub_get_mixer(audio_mixer_handle_t *out_mixer);

/**
 * @brief Get the shared audio capture handle
 *
 * @param[out] out_capture  Shared capture handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    out_capture is NULL
 *       - ESP_ERR_INVALID_STATE  Capture is not started
 *       - ESP_ERR_NOT_SUPPORTED  Board audio codec support is disabled
 */
esp_err_t audio_hub_get_capture(audio_capture_handle_t *out_capture);

#ifdef __cplusplus
}
#endif
