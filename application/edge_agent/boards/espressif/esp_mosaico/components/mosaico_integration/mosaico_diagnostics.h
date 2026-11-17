#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct mosaico_diagnostics_t *mosaico_diagnostics_handle_t;
typedef struct {
    uint16_t service_id;
    size_t stack_capture_bytes;
} mosaico_diagnostics_config_t;

// One board-lifetime owner of cross-task log streams and diagnostic RPCs.
esp_err_t mosaico_diagnostics_create(const mosaico_diagnostics_config_t *config,
                                    mosaico_diagnostics_handle_t *out);
// Quiesce log producers and RPC callers first. Refuses an in-flight stack capture.
esp_err_t mosaico_diagnostics_delete(mosaico_diagnostics_handle_t handle);
