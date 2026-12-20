/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Opaque audio playback engine handle
 */
typedef struct audio_playback_t *audio_playback_handle_t;

/**
 * @brief Initialize global audio extractor and decoder registrations
 *
 * Thread-safe and idempotent across playback instances.
 *
 * @return ESP_OK on success, or ESP_FAIL / ESP_ERR_NO_MEM on initialization failure
 */
esp_err_t audio_playback_init(void);

/**
 * @brief Audio playback lifecycle state
 */
typedef enum {
    AUDIO_PLAYER_IDLE = 0,  /*!< Idle, no active playback */
    AUDIO_PLAYER_PREPARING, /*!< Opening source and preparing decoder pipeline */
    AUDIO_PLAYER_PLAYING,   /*!< Actively decoding and writing PCM */
    AUDIO_PLAYER_PAUSED,    /*!< Playback paused */
    AUDIO_PLAYER_DRAINING,  /*!< Source finished, draining output sink */
    AUDIO_PLAYER_STOPPED,   /*!< Stopped by caller */
    AUDIO_PLAYER_FINISHED,  /*!< Completed playback and drained sink */
    AUDIO_PLAYER_ERROR,     /*!< Terminated with an error */
} audio_playback_state_t;

/**
 * @brief Classified playback failure category for diagnostics and UI messaging
 */
typedef enum {
    AUDIO_PLAYBACK_ERR_NONE = 0,     /*!< No failure */
    AUDIO_PLAYBACK_ERR_TIMEOUT,      /*!< Connect or stream read timed out */
    AUDIO_PLAYBACK_ERR_DNS,          /*!< DNS hostname resolution failed */
    AUDIO_PLAYBACK_ERR_CONNECT,      /*!< TCP connection failed */
    AUDIO_PLAYBACK_ERR_TLS,          /*!< TLS handshake or certificate error */
    AUDIO_PLAYBACK_ERR_HTTP_STATUS,  /*!< HTTP response returned non-2xx status */
    AUDIO_PLAYBACK_ERR_UNSUPPORTED,  /*!< Unsupported container or codec format */
    AUDIO_PLAYBACK_ERR_NETWORK,      /*!< Other HTTP transport or socket error */
    AUDIO_PLAYBACK_ERR_CANCELLED,    /*!< Aborted by stop or delete */
    AUDIO_PLAYBACK_ERR_IO,           /*!< Local file I/O, seek, or decoder error */
} audio_playback_error_t;

/**
 * @brief PCM audio stream format
 */
typedef struct {
    uint32_t sample_rate; /*!< Sample rate in Hz */
    uint8_t channels;     /*!< Number of audio channels (1 or 2) */
    uint8_t bits;         /*!< Bits per sample (16 or 32) */
} audio_playback_format_t;

/**
 * @brief Snapshot of playback state, stream metadata, and progress
 */
typedef struct {
    audio_playback_state_t state;          /*!< Current lifecycle state */
    audio_playback_format_t source_format; /*!< Decoded source PCM format */
    uint32_t bitrate;                      /*!< Source stream bitrate in bps (0 if unknown) */
    int64_t position_ms;                   /*!< Current playback position in milliseconds */
    int64_t duration_ms;                   /*!< Total stream duration in ms (0 if unknown) */
    esp_err_t last_error;                  /*!< Last ESP error code */
    audio_playback_error_t error_kind;     /*!< Classified error category */
    int http_status;                       /*!< HTTP status code, or 0 if not applicable */
    bool buffering;                        /*!< True while waiting on network buffering */
    bool loop;                             /*!< True when current source is looping */
} audio_playback_status_t;

/**
 * @brief HTTP header key-value entry
 */
typedef struct {
    const char *name;  /*!< HTTP header name */
    const char *value; /*!< HTTP header value */
} audio_playback_header_t;

/**
 * @brief Source descriptor passed to audio_playback_play()
 */
typedef struct {
    const char *uri;                        /*!< File path, file://, http://, or https:// URI */
    int64_t start_ms;                       /*!< Nonnegative start position in milliseconds */
    bool loop;                              /*!< Repeat playback from start upon EOS */
    uint32_t timeout_ms;                    /*!< Network connect/read timeout in ms (0 = default 10000) */
    const audio_playback_header_t *headers; /*!< Optional custom HTTP headers array */
    size_t header_count;                    /*!< Number of entries in headers */
} audio_playback_source_t;

/**
 * @brief PCM output write callback invoked from the playback actor thread
 *
 * @param[in]  data      PCM sample buffer in output_format
 * @param[in]  bytes     Number of bytes in data
 * @param[out] written   Number of bytes accepted (may be < bytes on partial write)
 * @param[in]  user_ctx  Opaque context from audio_playback_config_t
 *
 * @return
 *       - ESP_OK            Data accepted (or *written == 0 to signal backpressure)
 *       - ESP_ERR_TIMEOUT   Sink backpressure; actor retries shortly while remaining interruptible
 *       - Other             Fatal sink error, aborts playback
 */
typedef esp_err_t (*audio_playback_write_cb_t)(
    const void *data, size_t bytes, size_t *written, void *user_ctx);

/**
 * @brief Optional sink drain callback invoked during AUDIO_PLAYER_DRAINING
 *
 * @param[in] user_ctx  Opaque context from audio_playback_config_t
 *
 * @return
 *       - ESP_OK            Sink finished draining
 *       - ESP_ERR_TIMEOUT   Still draining; actor polls again shortly
 *       - Other             Fatal sink error
 */
typedef esp_err_t (*audio_playback_drain_cb_t)(void *user_ctx);

/**
 * @brief Optional sink reset callback invoked when opening, stopping, seeking, or restarting a loop
 *
 * @param[in] user_ctx  Opaque context from audio_playback_config_t
 */
typedef void (*audio_playback_reset_cb_t)(void *user_ctx);

/**
 * @brief Playback state-change event callback invoked from the playback actor thread
 *
 * @param[in] status    Updated playback status snapshot
 * @param[in] user_ctx  Opaque context from audio_playback_config_t
 */
typedef void (*audio_playback_event_cb_t)(
    const audio_playback_status_t *status, void *user_ctx);

/**
 * @brief Audio playback engine configuration
 */
typedef struct {
    audio_playback_format_t output_format; /*!< Required target PCM output format */
    audio_playback_write_cb_t write;       /*!< Required PCM sink callback */
    audio_playback_drain_cb_t drain;       /*!< Optional sink drain callback */
    audio_playback_reset_cb_t reset_sink;  /*!< Optional sink reset callback */
    audio_playback_event_cb_t event;       /*!< Optional state-change event callback */
    void *user_ctx;                        /*!< Shared user context passed to all callbacks */
} audio_playback_config_t;

/**
 * @brief Create an audio playback engine instance and start its actor task
 *
 * @param[in]  config      Engine configuration (copied internally)
 * @param[out] ret_player  Created playback handle
 *
 * @return ESP_OK on success, or ESP_ERR_INVALID_ARG / ESP_ERR_NO_MEM / ESP_FAIL
 */
esp_err_t audio_playback_create(
    const audio_playback_config_t *config,
    audio_playback_handle_t *ret_player);

/**
 * @brief Abort active playback, join the actor task, and destroy the engine
 *
 * @param[in] player  Playback handle (NULL is ignored)
 */
void audio_playback_delete(audio_playback_handle_t player);

/**
 * @brief Start asynchronous playback of a source URI
 *
 * Stops any current playback immediately before opening the new source.
 *
 * @param[in] player  Playback handle
 * @param[in] source  Source descriptor (strings and headers are copied internally)
 *
 * @return ESP_OK on command acceptance, or ESP_ERR_INVALID_ARG / ESP_ERR_NO_MEM
 */
esp_err_t audio_playback_play(
    audio_playback_handle_t player,
    const audio_playback_source_t *source);

/**
 * @brief Stop active playback immediately
 *
 * @param[in] player  Playback handle
 *
 * @return ESP_OK on success, or ESP_ERR_INVALID_ARG
 */
esp_err_t audio_playback_stop(audio_playback_handle_t player);

/**
 * @brief Pause active playback
 *
 * @param[in] player  Playback handle
 *
 * @return ESP_OK on success, or ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_STATE
 */
esp_err_t audio_playback_pause(audio_playback_handle_t player);

/**
 * @brief Resume paused playback
 *
 * @param[in] player  Playback handle
 *
 * @return ESP_OK on success, or ESP_ERR_INVALID_ARG / ESP_ERR_INVALID_STATE
 */
esp_err_t audio_playback_resume(audio_playback_handle_t player);

/**
 * @brief Seek to a target position in milliseconds
 *
 * Attempts in-place extractor seek first and falls back to reopening the source when needed.
 *
 * @param[in] player       Playback handle
 * @param[in] position_ms  Nonnegative target position in milliseconds
 *
 * @return ESP_OK on success, or error code on invalid state/failure
 */
esp_err_t audio_playback_seek(audio_playback_handle_t player, int64_t position_ms);

/**
 * @brief Retrieve a consistent snapshot of the current playback status
 *
 * @param[in]  player      Playback handle
 * @param[out] out_status  Status snapshot output
 *
 * @return ESP_OK on success, or ESP_ERR_INVALID_ARG
 */
esp_err_t audio_playback_get_status(
    audio_playback_handle_t player,
    audio_playback_status_t *out_status);

/**
 * @brief Return a human-readable string for a playback state
 *
 * @param[in] state  Playback state enum value
 *
 * @return Static NUL-terminated state name
 */
const char *audio_playback_state_name(audio_playback_state_t state);

/**
 * @brief Return a human-readable string for a classified playback error category
 *
 * @param[in] error_kind  Playback error enum value
 *
 * @return Static NUL-terminated error name, or NULL when AUDIO_PLAYBACK_ERR_NONE
 */
const char *audio_playback_error_name(audio_playback_error_t error_kind);

#ifdef __cplusplus
}
#endif
