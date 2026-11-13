// Stateless attachment helpers; files commit only after the complete bounded transfer succeeds.
#pragma once
#include "claw_im_gateway.h"
#define CLAW_IM_ATTACHMENT_EXT_BYTES 9
#define CLAW_IM_ATTACHMENT_MAX_BYTES (16 * 1024 * 1024)
typedef struct {
    const char *platform, *attachment_kind, *saved_path, *saved_dir, *saved_name;
    const char *original_filename, *mime, *caption, *source_key, *source_value;
    size_t size_bytes;
    int64_t saved_at_ms;
} claw_im_attachment_payload_config_t;
void claw_im_attachment_guess_extension(const char *url, const char *filename, const char *mime,
                                        char out[CLAW_IM_ATTACHMENT_EXT_BYTES]);
const char *claw_im_attachment_normalize_url(const char *url, char *out, size_t size);
esp_err_t claw_im_attachment_build_saved_paths(const char *root, const char *platform, const char *chat_id,
                                               const char *message_id, const char *kind, const char *extension,
                                               char *directory, size_t directory_size, char *name, size_t name_size,
                                               char *path, size_t path_size);
esp_err_t claw_im_attachment_download_url_to_file(const char *url, const char *path, size_t max_bytes,
                                                  const claw_im_gateway_control_t *control, size_t *out_bytes);
esp_err_t claw_im_attachment_save_buffer_to_file(const char *path, const unsigned char *bytes, size_t size,
                                                 const claw_im_gateway_control_t *control);
// On success, output is one malloc-owned complete JSON object. Failure leaves output NULL.
esp_err_t claw_im_attachment_build_payload_json(const claw_im_attachment_payload_config_t *config, char **output);
