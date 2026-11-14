// Own the console engine and its cooperative worker. SDK console/linenoise and
// default stdio are process-wide, so only one owner may exist. Serialize lifecycle
// calls; request_stop may also be called while the worker executes a command.
#pragma once
#include "esp_err.h"
#include <stdint.h>
typedef struct app_console_t *app_console_handle_t;
typedef struct {
    esp_err_t (*register_commands)(void *ctx);
    void *ctx;
} app_console_config_t;
esp_err_t app_console_create(const app_console_config_t *config, app_console_handle_t *out);
esp_err_t app_console_start(app_console_handle_t handle);
esp_err_t app_console_request_stop(app_console_handle_t handle);
esp_err_t app_console_join(app_console_handle_t handle, uint32_t timeout_ms);
// Requires a joined worker. A timeout never frees the console, IO or commands.
esp_err_t app_console_delete(app_console_handle_t handle);
