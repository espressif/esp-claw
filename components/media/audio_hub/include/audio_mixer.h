/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Track role in the audio mixer
 */
typedef enum {
    AUDIO_MIXER_TRACK_SYSTEM = 0, /*!< System playback track; active audio ducks the app track */
    AUDIO_MIXER_TRACK_APP,        /*!< Application playback track */
} audio_mixer_track_role_t;

/**
 * @brief Audio mixer handle
 *
 *        Mixes system and application PCM tracks with automatic ducking and writes the output
 *        stream to the board DAC codec.
 */
typedef struct audio_mixer_t     *audio_mixer_handle_t;

/**
 * @brief Audio mixer track handle
 */
typedef struct audio_mixer_track *audio_mixer_track_handle_t;

/**
 * @brief Audio mixer configuration
 */
typedef struct {
    uint32_t sample_rate;      /*!< Output sample rate in Hz */
    uint8_t  channels;         /*!< Number of output channels */
    uint8_t  bits;             /*!< Bits per sample */
    uint32_t frame_ms;         /*!< Mixer frame duration in milliseconds */
    float    system_full_gain; /*!< Linear gain applied to the system track (>= 0.0f) */
    float    app_full_gain;    /*!< Linear gain applied to the app track when unducked (>= 0.0f) */
    float    app_ducked_gain;  /*!< Linear gain applied to the app track while ducked (>= 0.0f) */
    uint32_t duck_release_ms;  /*!< Hold/fade release duration in milliseconds after system audio ends */
    int      output_volume;    /*!< Initial codec DAC output volume in [0, 100] */
} audio_mixer_config_t;

/**
 * @brief Default audio mixer configuration (16 kHz, 1 channel, 16-bit, 20 ms frames, volume 80)
 */
#define AUDIO_MIXER_DEFAULT_CONFIG()                                                                                   \
    {                                                                                                                  \
        .sample_rate = 16000, .channels = 1, .bits = 16, .frame_ms = 20, .system_full_gain = 1.0f,                    \
        .app_full_gain = 1.0f, .app_ducked_gain = 0.3f, .duck_release_ms = 300, .output_volume = 80,                  \
    }

/**
 * @brief Start an audio mixer instance
 *
 * @param[in]  config     Mixer configuration
 * @param[out] out_mixer  Created mixer handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or out_mixer is NULL, or config fields are out of range
 *       - ESP_ERR_NO_MEM         Out of memory or task creation failed
 *       - ESP_ERR_INVALID_STATE  Board DAC codec missing, failed to open, invalid UAC format, or esp_ae_mixer open failed
 *       - Others                 Error from esp_board_manager_get_device_handle()
 */
esp_err_t audio_mixer_start(const audio_mixer_config_t *config, audio_mixer_handle_t *out_mixer);

/**
 * @brief Stop and destroy an audio mixer instance
 *
 * @note Close all open tracks before calling this function.
 *
 * @param[in] mixer  Mixer handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  mixer is NULL
 */
esp_err_t audio_mixer_stop(audio_mixer_handle_t mixer);

/**
 * @brief Set the codec DAC output volume
 *
 * @param[in] mixer    Mixer handle
 * @param[in] percent  Output volume percentage in [0, 100]
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    mixer is NULL or percent is outside [0, 100]
 *       - ESP_ERR_INVALID_STATE  Codec device is not available
 *       - ESP_FAIL               Codec rejected the volume setting
 */
esp_err_t audio_mixer_set_output_volume(audio_mixer_handle_t mixer, int percent);

/**
 * @brief Get the current codec DAC output volume
 *
 *        Falls back to the cached volume if the codec does not support reading it back.
 *
 * @param[in]  mixer        Mixer handle
 * @param[out] out_percent  Current output volume percentage in [0, 100]
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    mixer or out_percent is NULL
 *       - ESP_ERR_INVALID_STATE  Codec device is not available
 */
esp_err_t audio_mixer_get_output_volume(audio_mixer_handle_t mixer, int *out_percent);

/**
 * @brief Set the codec DAC output mute state
 *
 * @param[in] mixer  Mixer handle
 * @param[in] mute   true to mute, false to unmute
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    mixer is NULL
 *       - ESP_ERR_INVALID_STATE  Codec device is not available
 *       - ESP_ERR_NOT_SUPPORTED  Codec does not support output mute
 *       - ESP_FAIL               Codec rejected the mute setting
 */
esp_err_t audio_mixer_set_output_mute(audio_mixer_handle_t mixer, bool mute);

/**
 * @brief Get the current codec DAC output mute state
 *
 *        Falls back to the cached mute state if the codec does not support reading it back.
 *
 * @param[in]  mixer      Mixer handle
 * @param[out] out_muted  Current mute state
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    mixer or out_muted is NULL
 *       - ESP_ERR_INVALID_STATE  Codec device is not available
 */
esp_err_t audio_mixer_get_output_mute(audio_mixer_handle_t mixer, bool *out_muted);

/**
 * @brief Open a playback track for a role
 *
 *        One system track and a configurable application track pool are available.
 *
 * @param[in]  mixer      Mixer handle
 * @param[in]  role       Track role
 * @param[in]  owner_tag  Non-empty owner label for diagnostics, copied internally
 * @param[out] out_track  Opened track handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    mixer, out_track, or owner_tag is NULL/empty, or invalid role
 *       - ESP_ERR_INVALID_STATE  Track pool is full
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t audio_mixer_open_track(audio_mixer_handle_t mixer, audio_mixer_track_role_t role, const char *owner_tag, audio_mixer_track_handle_t *out_track);

/**
 * @brief Close an open mixer track and discard queued audio
 *
 * @param[in] track  Track handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    track is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Track is already closed
 */
esp_err_t audio_mixer_close_track(audio_mixer_track_handle_t track);

/**
 * @brief Write PCM bytes into a mixer track ring buffer
 *
 *        Retries briefly up to an internal timeout if the ring buffer is full.
 *
 * @param[in] track  Track handle
 * @param[in] pcm    PCM sample buffer in the mixer's native format
 * @param[in] bytes  Number of bytes to write
 *
 * @return Number of bytes accepted into the ring buffer, or 0 on invalid arguments or closed track
 */
size_t audio_mixer_track_write(audio_mixer_track_handle_t track, const void *pcm, size_t bytes);

/**
 * @brief Runtime queue and underrun statistics for a mixer track
 */
typedef struct {
    size_t queued_bytes;      /*!< Bytes currently buffered in the track ring */
    size_t capacity_bytes;    /*!< Total ring buffer capacity in bytes */
    uint64_t consumed_frames; /*!< Frames consumed by the mixer since streaming began */
    uint64_t missing_frames;  /*!< Frames zero-filled due to underrun since streaming began */
    size_t in_flight_bytes;   /*!< Track bytes removed from the ring but not yet submitted to the codec */
    esp_err_t last_error;     /*!< Sticky codec/mixing error for this streaming generation */
} audio_mixer_track_status_t;

/**
 * @brief Read current queue occupancy and frame counters for a track
 *
 *        Frame counters start on the first PCM write and reset on open or audio_mixer_track_stop().
 *        Idle periods after the first write are counted as missing frames until stopped.
 *
 * @param[in]  track   Track handle
 * @param[out] status  Track status snapshot
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    track or status is NULL
 *       - ESP_ERR_INVALID_STATE  Track is closed
 */
esp_err_t audio_mixer_track_get_status(audio_mixer_track_handle_t track, audio_mixer_track_status_t *status);

/**
 * @brief Space or submission state notification
 *
 * @note Runs under the track IO lock; must only signal a waiter and never call mixer APIs.
 * @param[in] ctx Borrowed callback context, retained until unregister or track close returns
 */
typedef void (*audio_mixer_space_cb_t)(void *ctx);

/**
 * @brief Register a notification, or synchronously unregister an existing callback
 *
 * @param[in] track Open track
 * @param[in] cb Notification callback, or NULL to unregister
 * @param[in] ctx Borrowed context, ignored when cb is NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Track is NULL or invalid
 *       - ESP_ERR_INVALID_STATE Track is closed
 */
esp_err_t audio_mixer_track_register_space_cb(audio_mixer_track_handle_t track, audio_mixer_space_cb_t cb, void *ctx);

/**
 * @brief Accept as many complete PCM frames as immediately fit
 *
 * @param[in] track Open track
 * @param[in] pcm PCM data; must not be NULL
 * @param[in] bytes Frame-aligned byte count
 * @return Bytes accepted, or 0 when full, closed, failed or invalid
 */
size_t audio_mixer_track_try_write(audio_mixer_track_handle_t track, const void *pcm, size_t bytes);

/**
 * @brief Set a track gain with a processing-block ramp
 *
 * @param[in] track Open track
 * @param[in] gain Finite linear gain in [0, 2]
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Track or gain is invalid
 *       - ESP_ERR_INVALID_STATE Track is closed
 */
esp_err_t audio_mixer_track_set_gain(audio_mixer_track_handle_t track, float gain);

/**
 * @brief Query application track capacity and occupied slots
 *
 * @param[in] mixer Mixer instance
 * @param[out] total Configured capacity; must not be NULL
 * @param[out] used Occupied or closing slots; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Any argument is NULL
 */
esp_err_t audio_mixer_get_app_track_usage(audio_mixer_handle_t mixer, size_t *total, size_t *used);

/**
 * @brief Wait until queued and in-flight PCM has been successfully submitted to the codec
 *
 * @note The producer must be quiesced. This is not a DMA or acoustic completion barrier.
 *
 * @param[in] track  Track handle
 *
 * @return
 *       - ESP_OK                 Track PCM successfully submitted
 *       - ESP_ERR_INVALID_ARG    track is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Track is closed
 *       - ESP_ERR_TIMEOUT        Submission did not complete within the internal wait limit
 *       - ESP_FAIL               Mixing or codec write failed
 */
esp_err_t audio_mixer_track_flush(audio_mixer_track_handle_t track);

/**
 * @brief Immediately discard queued PCM data and reset streaming counters on a track
 *
 * @param[in] track  Track handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  track is NULL or invalid
 */
esp_err_t audio_mixer_track_stop(audio_mixer_track_handle_t track);

/**
 * @brief Query the mixer PCM format required for writing to a track
 *
 * @param[in]  track        Track handle
 * @param[out] sample_rate  Sample rate in Hz, or NULL to ignore
 * @param[out] channels     Channel count, or NULL to ignore
 * @param[out] bits         Bits per sample, or NULL to ignore
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  track is NULL or invalid
 */
esp_err_t audio_mixer_track_info(audio_mixer_track_handle_t track, uint32_t *sample_rate, uint8_t *channels, uint8_t *bits);

/**
 * @brief Get the resolved instance configuration without opening a stream
 *
 * @param[in] instance Running instance; must not be NULL
 * @param[out] config Snapshot destination; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Either argument is NULL
 */
esp_err_t audio_mixer_get_config(audio_mixer_handle_t instance, audio_mixer_config_t *config);

#ifdef __cplusplus
}
#endif
