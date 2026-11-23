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
 * @brief Configuration passed to audio_hub_start().
 */
typedef struct {
    audio_mixer_config_t mixer;
    audio_capture_config_t capture;
} audio_hub_config_t;

#define AUDIO_HUB_DEFAULT_CONFIG()                                                                                     \
    {                                                                                                                  \
        .mixer = AUDIO_MIXER_DEFAULT_CONFIG(), .capture = AUDIO_CAPTURE_DEFAULT_CONFIG(),                              \
    }

/**
 * @brief Starts the shared mixer and capture hub.
 *
 * @param config Required service configuration, e.g. AUDIO_HUB_DEFAULT_CONFIG().
 * @return ESP_OK on success, or an error from the failed component.
 */
esp_err_t audio_hub_start(const audio_hub_config_t *config);

/**
 * @brief Returns whether both audio hubs are running.
 */
bool audio_hub_is_started(void);

// Quiesce all mixer/capture clients before stopping; release partial starts too.
esp_err_t audio_hub_stop(void);

/**
 * @brief Gets the shared mixer handle.
 *
 * @param out_mixer Output handle.
 * @return ESP_OK on success, or ESP_ERR_INVALID_STATE when not started.
 */
esp_err_t audio_hub_get_mixer(audio_mixer_handle_t *out_mixer);

/**
 * @brief Gets the shared capture handle.
 *
 * @param out_capture Output handle.
 * @return ESP_OK on success, or ESP_ERR_INVALID_STATE when not started.
 */
esp_err_t audio_hub_get_capture(audio_capture_handle_t *out_capture);

#ifdef __cplusplus
}
#endif
