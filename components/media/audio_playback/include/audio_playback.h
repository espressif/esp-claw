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
 * @brief Audio playback instance handle
 *
 *        Decodes audio URIs and converts them to a configured PCM output format delivered
 *        through a caller-supplied write callback.
 */
typedef struct audio_playback_t *audio_playback_handle_t;

/**
 * @brief Initialize shared media adapters and codec registrations without opening hardware
 *
 * @note Thread-safe and idempotent; registered defaults remain valid for the process lifetime.
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_NO_MEM Initialization lock allocation failed
 *       - ESP_FAIL A shared media registration failed
 */
esp_err_t audio_playback_init(void);

/**
 * @brief Audio playback lifecycle state
 */
typedef enum {
    AUDIO_PLAYER_IDLE = 0,  /*!< Idle, no active playback */
    AUDIO_PLAYER_PLAYING,   /*!< Actively playing */
    AUDIO_PLAYER_PAUSED,    /*!< Playback paused */
    AUDIO_PLAYER_STOPPED,   /*!< Stopped by caller */
    AUDIO_PLAYER_FINISHED,  /*!< Reached end of stream */
    AUDIO_PLAYER_ERROR,     /*!< Terminated with an error */
    AUDIO_PLAYER_PREPARING, /*!< Opening source and preparing decoders */
} audio_playback_state_t;

/**
 * @brief Linear PCM format descriptor
 */
typedef struct {
    uint32_t sample_rate; /*!< Sample rate in Hz */
    uint8_t channels;     /*!< Number of channels */
    uint8_t bits;         /*!< Bits per sample (non-zero multiple of 8) */
} audio_playback_format_t;

/**
 * @brief Snapshot of playback state, stream metadata and progress
 */
typedef struct {
    audio_playback_state_t state;          /*!< Current playback state */
    audio_playback_format_t source_format; /*!< Decoded source stream PCM format */
    uint32_t bitrate;                      /*!< Source stream bitrate in bits per second */
    int64_t position_ms;                   /*!< Current playback position in milliseconds */
    int64_t duration_ms;                   /*!< Total stream duration in milliseconds */
    esp_err_t last_error;                  /*!< Last playback error code */
    bool buffering;                        /*!< True while waiting for network buffering */
} audio_playback_status_t;

/**
 * @brief PCM output write callback invoked by the audio render pipeline
 *
 * @param[in] data      PCM sample buffer in the configured output format
 * @param[in] bytes     Number of bytes in data
 * @param[in] user_ctx  Opaque context registered in audio_playback_config_t
 *
 * @return ESP_OK if the data was accepted, or an error code to abort rendering
 */
typedef esp_err_t (*audio_playback_write_cb_t)(
    const void *data, size_t bytes, void *user_ctx);

/**
 * @brief Playback state-change event callback
 *
 * @param[in] status    Updated playback status snapshot
 * @param[in] user_ctx  Opaque context registered in audio_playback_config_t
 */
typedef void (*audio_playback_event_cb_t)(
    const audio_playback_status_t *status, void *user_ctx);

/**
 * @brief Audio playback creation configuration
 */
typedef struct {
    audio_playback_format_t output_format; /*!< Required target PCM output format */
    audio_playback_write_cb_t write;       /*!< Required PCM output sink callback */
    void *write_ctx;                       /*!< User context passed to write */
    audio_playback_event_cb_t event;       /*!< Optional state-change notification callback */
    void *event_ctx;                       /*!< User context passed to event */
} audio_playback_config_t;

/**
 * @brief Create an audio playback instance
 *
 * @param[in]  config      Playback configuration, copied internally
 * @param[out] ret_player  Created playback handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, ret_player, or config->write is NULL, or output_format is invalid
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - ESP_FAIL             Failed to initialize media defaults, render pipeline, or player
 */
esp_err_t audio_playback_create(
    const audio_playback_config_t *config,
    audio_playback_handle_t *ret_player);

/**
 * @brief Stop and destroy an audio playback instance
 *
 *        Suppresses further event callbacks before stopping and freeing resources.
 *
 * @param[in] player  Playback handle, NULL is ignored
 */
void audio_playback_delete(audio_playback_handle_t player);

/**
 * @brief Start playback of an audio URI
 *
 *        Stops any active or paused playback before starting the new URI.
 *
 * @param[in] player               Playback handle
 * @param[in] uri                  Non-empty source URI (e.g. file path or URL)
 * @param[in] total_bytes          Reserved for total stream size (currently unused)
 * @param[in] wait_until_finished  If true, block until playback completes or fails
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    player or uri is NULL/empty, or player rejected arguments
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_TIMEOUT        Player operation timed out
 *       - ESP_ERR_NOT_SUPPORTED  Unsupported source or format
 *       - ESP_ERR_INVALID_STATE  Invalid player state
 *       - ESP_FAIL               Other playback error
 */
esp_err_t audio_playback_play(audio_playback_handle_t player,
                              const char *uri, uint64_t total_bytes,
                              bool wait_until_finished);

/**
 * @brief Open a URI at a media position before starting its render pipeline
 * @param[in] player Playback handle; must not be NULL
 * @param[in] uri Source URI; must not be NULL or empty
 * @param[in] position_ms Nonnegative start position in milliseconds
 * @param[in] wait_until_finished Block until completion when true
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Invalid handle, URI or position
 *       - Others Error propagated from source setup, seek or run
 */
esp_err_t audio_playback_play_at(audio_playback_handle_t player, const char *uri, int64_t position_ms, bool wait_until_finished);

/**
 * @brief Stop active playback
 *
 * @param[in] player  Playback handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    player is NULL or invalid
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_TIMEOUT        Player operation timed out
 *       - ESP_ERR_NOT_SUPPORTED  Operation not supported
 *       - ESP_ERR_INVALID_STATE  Invalid player state
 *       - ESP_FAIL               Other player error
 */
esp_err_t audio_playback_stop(audio_playback_handle_t player);

/**
 * @brief Pause active playback
 *
 * @param[in] player  Playback handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    player is NULL or invalid
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_TIMEOUT        Player operation timed out
 *       - ESP_ERR_NOT_SUPPORTED  Operation not supported
 *       - ESP_ERR_INVALID_STATE  Invalid player state
 *       - ESP_FAIL               Other player error
 */
esp_err_t audio_playback_pause(audio_playback_handle_t player);

/**
 * @brief Resume paused playback
 *
 * @param[in] player  Playback handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    player is NULL or invalid
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_TIMEOUT        Player operation timed out
 *       - ESP_ERR_NOT_SUPPORTED  Operation not supported
 *       - ESP_ERR_INVALID_STATE  Invalid player state
 *       - ESP_FAIL               Other player error
 */
esp_err_t audio_playback_resume(audio_playback_handle_t player);

/**
 * @brief Seek an active or paused playback instance in place
 *
 * @param[in] player       Playback handle
 * @param[in] position_ms  Nonnegative target position in milliseconds
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid handle or negative position
 *       - ESP_ERR_INVALID_STATE  Player is not playing or paused, or is deleting/seeking
 *       - ESP_ERR_TIMEOUT        Seek did not complete within the internal wait limit
 *       - Others                 Error reported by the underlying player
 */
esp_err_t audio_playback_seek(audio_playback_handle_t player, int64_t position_ms);

/**
 * @brief Refresh and retrieve the current playback status
 *
 * @param[in]  player      Playback handle
 * @param[out] out_status  Current playback status snapshot
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  player or out_status is NULL
 */
esp_err_t audio_playback_get_status(
    audio_playback_handle_t player,
    audio_playback_status_t *out_status);

/**
 * @brief Return a human-readable string for a playback state
 *
 * @param[in] state  Playback state enum value
 *
 * @return Static NUL-terminated state name, or "unknown" for out-of-range values
 */
const char *audio_playback_state_name(audio_playback_state_t state);

#ifdef __cplusplus
}
#endif
