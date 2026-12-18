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
 * @brief Subscriber role for the audio capture hub
 */
typedef enum {
    AUDIO_CAPTURE_SUB_SYSTEM = 0, /*!< System-level subscriber slot */
    AUDIO_CAPTURE_SUB_APP,        /*!< Application-level subscriber slot */
} audio_capture_subscriber_role_t;

/**
 * @brief Audio capture hub handle
 *
 *        Reads PCM frames from the board ADC codec and fans them out to a system subscriber and an application subscriber pool, with optional per-subscriber format conversion.
 */
typedef struct audio_capture_t          *audio_capture_handle_t;

/**
 * @brief Audio capture subscriber handle
 */
typedef struct audio_capture_subscriber *audio_capture_sub_handle_t;

/**
 * @brief Maximum supported codec ADC input gain in dB
 */
#define AUDIO_CAPTURE_INPUT_GAIN_DB_MAX 42.0f

/**
 * @brief Audio capture hub configuration
 */
typedef struct {
    uint32_t sample_rate; /*!< Capture sample rate in Hz */
    uint8_t  channels;    /*!< Number of capture channels */
    uint8_t  bits;        /*!< Bits per sample */
    uint32_t frame_ms;    /*!< Frame duration in milliseconds */
    uint32_t ring_frames; /*!< Per-subscriber ring buffer depth in frames */
} audio_capture_config_t;

/**
 * @brief Default audio capture configuration (16 kHz, 1 channel, 16-bit, 20 ms frames, 8-frame ring)
 */
#define AUDIO_CAPTURE_DEFAULT_CONFIG()                                                                                 \
    {                                                                                                                  \
        .sample_rate = 16000, .channels = 1, .bits = 16, .frame_ms = 20, .ring_frames = 8,                            \
    }

/**
 * @brief Target PCM format for a capture subscriber
 *
 *        Any field set to 0 inherits the hub's capture format.
 */
typedef struct {
    uint32_t sample_rate; /*!< Target sample rate in Hz, or 0 to inherit */
    uint8_t  channels;    /*!< Target channel count, or 0 to inherit */
    uint8_t  bits;        /*!< Target bits per sample, or 0 to inherit */
    uint32_t ring_frames; /*!< Ring depth in processing blocks, or 0 to inherit */
} audio_capture_sub_format_t;

/**
 * @brief Start an audio capture hub instance
 *
 * @param[in]  config       Capture configuration (all fields must be non-zero)
 * @param[out] out_capture  Created capture hub handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or out_capture is NULL, or a config field is zero
 *       - ESP_ERR_NO_MEM         Out of memory or task creation failed
 *       - ESP_ERR_INVALID_STATE  Board ADC codec handle missing, failed to open, or invalid UAC format
 *       - Others                 Error from esp_board_manager_get_device_handle()
 */
esp_err_t audio_capture_start(const audio_capture_config_t *config, audio_capture_handle_t *out_capture);

/**
 * @brief Stop and destroy an audio capture hub instance
 *
 * @note Close all open subscribers before calling this function.
 *
 * @param[in] capture  Capture hub handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  capture is NULL
 */
esp_err_t audio_capture_stop(audio_capture_handle_t capture);

/**
 * @brief Set the codec ADC input gain in dB
 *
 * @param[in] capture  Capture hub handle
 * @param[in] gain_db  Input gain in dB, in [0, AUDIO_CAPTURE_INPUT_GAIN_DB_MAX]
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    capture is NULL or gain_db is out of range
 *       - ESP_ERR_INVALID_STATE  Codec is not open
 *       - ESP_FAIL               Codec rejected the gain setting
 */
esp_err_t audio_capture_set_input_gain(audio_capture_handle_t capture, float gain_db);

/**
 * @brief Get the current codec ADC input gain in dB
 *
 *        Falls back to the cached gain if the codec does not support reading it back.
 *
 * @param[in]  capture      Capture hub handle
 * @param[out] out_gain_db  Current input gain in dB
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    capture or out_gain_db is NULL
 *       - ESP_ERR_INVALID_STATE  Codec is not open
 */
esp_err_t audio_capture_get_input_gain(audio_capture_handle_t capture, float *out_gain_db);

/**
 * @brief Set the codec ADC input mute state
 *
 * @param[in] capture  Capture hub handle
 * @param[in] mute     true to mute, false to unmute
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    capture is NULL
 *       - ESP_ERR_INVALID_STATE  Codec is not open
 *       - ESP_ERR_NOT_SUPPORTED  Codec does not support input mute
 *       - ESP_FAIL               Codec rejected the mute setting
 */
esp_err_t audio_capture_set_input_mute(audio_capture_handle_t capture, bool mute);

/**
 * @brief Get the current codec ADC input mute state
 *
 *        Falls back to the cached mute state if the codec does not support reading it back.
 *
 * @param[in]  capture    Capture hub handle
 * @param[out] out_muted  Current mute state
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    capture or out_muted is NULL
 *       - ESP_ERR_INVALID_STATE  Codec is not open
 */
esp_err_t audio_capture_get_input_mute(audio_capture_handle_t capture, bool *out_muted);

/**
 * @brief Open a capture subscriber for a role
 *
 *        One system subscriber and a configurable application subscriber pool are available.
 *
 * @param[in]  capture    Capture hub handle
 * @param[in]  role       Subscriber role
 * @param[in]  fmt        Desired PCM format, or NULL to inherit the hub format
 * @param[in]  owner_tag  Non-empty owner label for diagnostics, copied internally
 * @param[out] out_sub    Opened subscriber handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    capture, out_sub, or owner_tag is NULL/empty, or invalid role
 *       - ESP_ERR_INVALID_STATE  Pool is full or audio format converter initialization failed
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t audio_capture_open_subscriber(audio_capture_handle_t capture, audio_capture_subscriber_role_t role, const audio_capture_sub_format_t *fmt, const char *owner_tag, audio_capture_sub_handle_t *out_sub);

/**
 * @brief Query application subscriber capacity and occupied slots
 *
 * @param[in] capture Capture instance
 * @param[out] total Configured application capacity; must not be NULL
 * @param[out] used Slots being opened, used or closed; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Any argument is NULL
 */
esp_err_t audio_capture_get_app_sub_usage(audio_capture_handle_t capture, size_t *total, size_t *used);

/**
 * @brief Close an open capture subscriber and release its ring buffer and converters
 *
 *        Synchronizes with the capture task so no further ready callbacks fire after return.
 *
 * @param[in] sub  Subscriber handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    sub is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Subscriber is already closed
 */
esp_err_t audio_capture_close_subscriber(audio_capture_sub_handle_t sub);

/**
 * @brief Discard all queued PCM data for a subscriber
 *
 * @param[in] sub  Subscriber handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    sub is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Subscriber is closed
 */
esp_err_t audio_capture_sub_flush(audio_capture_sub_handle_t sub);

/**
 * @brief Read captured PCM bytes from a subscriber in its target format
 *
 *        timeout_ms of 0 performs a non-blocking read; UINT32_MAX waits indefinitely until
 *        bytes arrive or the subscriber is closed.
 *
 * @param[in]  sub         Subscriber handle
 * @param[out] pcm         Destination buffer
 * @param[in]  bytes       Maximum number of bytes to read
 * @param[in]  timeout_ms  Maximum wait time in milliseconds (0 for non-blocking, UINT32_MAX forever)
 *
 * @return Number of bytes actually read, or 0 on invalid arguments, timeout, or closed subscriber
 */
size_t audio_capture_sub_read(audio_capture_sub_handle_t sub, void *pcm, size_t bytes, uint32_t timeout_ms);

/**
 * @brief Query the resolved PCM format of a subscriber
 *
 * @param[in]  sub          Subscriber handle
 * @param[out] sample_rate  Sample rate in Hz, or NULL to ignore
 * @param[out] channels     Channel count, or NULL to ignore
 * @param[out] bits         Bits per sample, or NULL to ignore
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  sub is NULL
 */
esp_err_t audio_capture_sub_info(audio_capture_sub_handle_t sub, uint32_t *sample_rate, uint8_t *channels, uint8_t *bits);

/**
 * @brief Get the total number of bytes discarded due to ring overflow since the subscriber opened
 *
 * @param[in]  sub            Subscriber handle
 * @param[out] dropped_bytes  Cumulative dropped byte count
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    sub or dropped_bytes is NULL
 *       - ESP_ERR_INVALID_STATE  Subscriber is closed
 */
esp_err_t audio_capture_sub_get_dropped_bytes(audio_capture_sub_handle_t sub, uint64_t *dropped_bytes);

/**
 * @brief Subscriber data-ready notification callback
 *
 * @note Invoked on the capture task (or registration task if data is already queued) while
 *       holding the hub lock. Only signal a consumer; do not block or call hub APIs.
 *       Closing the subscriber synchronizes with the last callback invocation.
 *
 * @param[in] ctx  User context passed to audio_capture_sub_register_ready_cb()
 */
typedef void (*audio_capture_ready_cb_t)(void *ctx);

/**
 * @brief Register or clear a data-ready callback on a subscriber
 *
 *        If cb is non-NULL and unread data is already buffered, cb is invoked immediately
 *        before returning.
 *
 * @param[in] sub  Subscriber handle
 * @param[in] cb   Ready callback, or NULL to clear
 * @param[in] ctx  Opaque user context passed to cb
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    sub is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Subscriber is closed
 */
esp_err_t audio_capture_sub_register_ready_cb(audio_capture_sub_handle_t sub, audio_capture_ready_cb_t cb, void *ctx);

/**
 * @brief Get the number of unread bytes currently buffered for a subscriber
 *
 * @param[in] sub  Subscriber handle
 *
 * @return Buffered byte count, or 0 if sub is NULL or closed
 */
size_t audio_capture_sub_available(audio_capture_sub_handle_t sub);

/**
 * @brief Get the resolved instance configuration without opening a stream
 *
 * @param[in] instance Running instance; must not be NULL
 * @param[out] config Snapshot destination; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Either argument is NULL
 */
esp_err_t audio_capture_get_config(audio_capture_handle_t instance, audio_capture_config_t *config);

/**
 * @brief Get the sticky read or conversion error of the current subscription
 * @note Queued PCM remains readable; close and reopen to clear a terminal error.
 * @param[in] sub Open subscriber; must not be NULL
 * @param[out] error First terminal error, or ESP_OK; must not be NULL
 * @return
 *       - ESP_OK On success
 *       - ESP_ERR_INVALID_ARG Invalid subscriber or NULL output
 *       - ESP_ERR_INVALID_STATE Subscriber is closed
 */
esp_err_t audio_capture_sub_get_error(audio_capture_sub_handle_t sub, esp_err_t *error);

#ifdef __cplusplus
}
#endif
