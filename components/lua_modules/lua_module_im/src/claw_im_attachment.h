/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Stateless attachment helpers; files commit only after the complete bounded transfer succeeds.
#pragma once
#include "claw_im_gateway.h"
#define CLAW_IM_ATTACHMENT_EXT_BYTES 9
#define CLAW_IM_ATTACHMENT_MAX_BYTES (16 * 1024 * 1024)
#define CLAW_IM_ATTACHMENT_MIME_BYTES 96
typedef struct {
    const char *url, *path;
    size_t max_bytes;
    const char *authorization; // Optional, borrowed for this call; HTTPS only, never follows redirects.
    const claw_im_gateway_control_t *control;
} claw_im_attachment_download_config_t;
typedef struct {
    size_t size_bytes;
    int http_status; // Available after a response, even on failure; size/mime stay empty on failure.
    char mime[CLAW_IM_ATTACHMENT_MIME_BYTES]; // Media type only, without parameters; empty if absent.
} claw_im_attachment_download_result_t;
typedef struct {
    const char *platform, *attachment_kind, *saved_path, *saved_dir, *saved_name;
    const char *original_filename, *mime, *caption, *source_key, *source_value;
    size_t size_bytes;
    int64_t saved_at_ms;
} claw_im_attachment_payload_config_t;
typedef esp_err_t (*claw_im_attachment_write_fn)(const unsigned char *bytes, size_t size, void *ctx);
// Producer must call the supplied writer synchronously and never retain it. Any writer/producer error
// discards the temporary file, even if the producer accidentally ignores a writer error.
typedef esp_err_t (*claw_im_attachment_produce_fn)(claw_im_attachment_write_fn write, void *write_ctx, void *ctx);
typedef struct {
    const char *path;
    size_t max_bytes; // 0 => 16 MiB. Applies to committed plaintext, independently of wire encoding.
    const claw_im_gateway_control_t *control;
    claw_im_attachment_produce_fn produce;
    void *ctx;
} claw_im_attachment_stream_config_t;
esp_err_t claw_im_attachment_save_stream(const claw_im_attachment_stream_config_t *config, size_t *size_bytes);
void claw_im_attachment_guess_extension(const char *url, const char *filename, const char *mime,
                                        char out[CLAW_IM_ATTACHMENT_EXT_BYTES]);
const char *claw_im_attachment_normalize_url(const char *url, char *out, size_t size);
esp_err_t claw_im_attachment_build_saved_paths(const char *root, const char *platform, const char *chat_id,
                                               const char *message_id, const char *kind, const char *extension,
                                               char *directory, size_t directory_size, char *name, size_t name_size,
                                               char *path, size_t path_size);
esp_err_t claw_im_attachment_download(const claw_im_attachment_download_config_t *config,
                                      claw_im_attachment_download_result_t *out);
esp_err_t claw_im_attachment_save_buffer_to_file(const char *path, const unsigned char *bytes, size_t size,
                                                 const claw_im_gateway_control_t *control);
// On success, output is one malloc-owned complete JSON object. Failure leaves output NULL.
esp_err_t claw_im_attachment_build_payload_json(const claw_im_attachment_payload_config_t *config, char **output);
